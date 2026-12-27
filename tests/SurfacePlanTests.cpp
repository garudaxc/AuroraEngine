#include "Render/MeshGen/SurfaceGraph.h"
#include "Render/MeshGen/ProceduralMaterial.h"
#include <stdexcept>

using namespace Aurora;
using namespace Aurora::MeshGen;
using namespace Aurora::TextureGen;
using nlohmann::json;

namespace
{
void Check(bool result, const std::string& what)
{
    if (!result)
        throw std::runtime_error("surface: " + what);
}
std::shared_ptr<const SurfacePlan> Compile(const json& doc)
{
    std::string error;
    ProceduralMaterialDesc mat;
    if (!ParseProceduralMaterial("probe", doc, mat, error) || !mat.surface)
        throw std::runtime_error("surface: " + error);
    return mat.surface;
}
void Invalid(const json& doc)
{
    std::string error;
    Check(!ValidateProceduralMaterials(doc, error) && !error.empty(), "accepted " + doc.dump());
}
} // namespace

void CheckSurfacePlans()
{
    const auto schema = SurfaceSchema();
    const auto paint = schema.at("example");
    auto enamel = Compile(paint);
    Check(enamel->paint && enamel->packDispatches == 3 && enamel->Has("normal"), "painted metal");
    for (const auto& preset : schema.at("presets"))
    {
        auto doc = paint;
        auto& surface = doc["surface_graph"];
        surface["layers"] = json::array({{{"id","body"}, {"preset",preset}}});
        surface.erase("tint_mode");
        doc.erase("paint_tint");
        const auto result = Compile(doc);
        Check(result->Has("base_color") && result->Has("roughness") && result->Has("normal"), preset.dump());
    }
    auto other = paint;
    other["paint_tint"] = "#1155CC";
    Check(Compile(other)->key == enamel->key, "tint changed graph identity");
    other["surface_graph"]["seed"] = 99;
    Check(Compile(other)->key != enamel->key, "seed did not change graph identity");
    auto preview = enamel->Preview(128);
    Check(preview.MaxEdge() == 128 && preview.residentBytes < enamel->residentBytes &&
          preview.key != enamel->key && enamel->MaxEdge() == 512, "preview is independent");
    const auto base = size_t(Map::Base), orm = size_t(Map::Orm);
    json doc = json::parse(R"({"surface_graph":{"schema_version":1,"width":31,"height":17,
        "nodes":{"field":{"op":"FBM"},"dead":{"op":"Constant","value":0.6}},
        "outputs":{"base_color":"field","roughness":"field","ao":0.7}}})");
    auto p = Compile(doc);
    Check(p->dispatches == 2 && p->sharedNodes == 1 && p->packDispatches == 2 &&
          p->mipDispatches == 8 && p->Work() == 12, "graph sharing and odd mip counts");
    Check(p->residentBytes == (31*17+15*8+7*4+3*2+1)*8 && p->temporaryBytes == (31*17+1)*2, "memory budget");
    auto field = p->named.at("field");
    Check(p->nodes[field].step.lastRead == p->nodes.size()+orm && p->RequiredNodes(1u << base)[field], "last reader");
    auto& graph = doc["surface_graph"];
    graph["nodes"]["dead"]["value"] = 0.8;
    Check(Compile(doc)->key == p->key, "unrelated declaration invalidated textures");
    graph["outputs"]["ao"] = 0.3;
    auto q = Compile(doc);
    Check(p->maps[base].key == q->maps[base].key && p->maps[orm].key != q->maps[orm].key, "per-map keys");
    graph["outputs"].erase("roughness");
    q = Compile(doc);
    Check(q->nodes[q->named.at("field")].step.lastRead == q->nodes.size()+base, "removed consumer");
    graph["nodes"]["dead"] = {{"op","Remap"},{"source","dead"}};
    Invalid(doc);
    graph["nodes"].erase("dead");
    graph["outputs"]["normal"] = "field";
    Invalid(doc);
    graph["outputs"].erase("normal");
    graph["outputs"]["ao"] = "#335577";
    Invalid(doc);
    graph["outputs"].erase("ao");
    graph["schema_version"] = 0;
    Invalid(doc);
    graph["schema_version"] = 1;
    doc["textures"] = {{"base_color","rock"}};
    Invalid(doc);
    doc.erase("textures");
    graph["inputs"]["other"] = {{"constant",1.0}};
    Invalid(doc);
    graph.erase("inputs");
    graph["nodes"]["field"] = {{"op","Input"},{"slot","metal"}};
    Invalid(doc);
    graph["inputs"]["metal"] = {{"constant","#cc4488"},{"color_space","srgb"}};
    Check(Compile(doc)->missing.empty(), "bound slot");
    graph["inputs"]["metal"] = {{"recipe","rust"}};
    Invalid(doc);
    graph["inputs"]["metal"] = {{"constant","invalid"}};
    Invalid(doc);
    graph.erase("inputs");
    graph["width"] = 2049;
    Invalid(doc);

    auto typed=json::parse(R"({"surface_graph":{"schema_version":1,"nodes":{
        "input":{"op":"Input","slot":"height"},
        "inverse":{"op":"Invert","source":"input"},
        "mix":{"op":"Blend","base":"inverse","layer":"input","mask":"inverse"},
        "flat":{"op":"Constant","value":0.5},"rgb":{"op":"Constant","value":[0.5,0.5,0.5]}},
        "outputs":{"base_color":"rgb","roughness":"flat","height":"mix","ao":"inverse"}}})");
    auto unresolved=Compile(typed);
    Check(unresolved->missing.count("height") && unresolved->Branch("rgb").missing.empty(),"branch requirements");
    Check(unresolved->Branch("inverse").missing.count("height"),"dropped live input");
    typed["surface_graph"]["inputs"]["height"]={{"constant",.5}};
    auto bound=Compile(typed);
    Check(bound->named.at("flat")!=bound->named.at("rgb"),"scalar aliased to a vector");
    Check(bound->nodes.at(bound->named.at("mix")).step.scalar,"bound scalar was not propagated");
    Check(bound->nodes.at(bound->named.at("flat")).key!=bound->nodes.at(bound->named.at("rgb")).key,
          "output type missing from persistent signature");
    auto invalid=typed;
    invalid["surface_graph"]["inputs"]["height"]={{"constant","#555555"}};
    Invalid(invalid);
    invalid=typed;
    invalid["surface_graph"]["nodes"]["unused"]={{"op","NormalFromHeight"},{"source","rgb"}};
    Invalid(invalid);
    invalid=typed;
    invalid["surface_graph"]["outputs"]["ao"]=1.3;
    Invalid(invalid);
    for (const auto& field:{"alpha_cutoff","roughness","metallic"})
    {
        invalid=typed;
        invalid[field]=1.2;
        Invalid(invalid);
    }
    invalid=typed;
    invalid["base_color"]={0,.9,-2};
    Invalid(invalid);
    invalid=typed;
    invalid["surface_graph"]["inputs"]["height"]["seed"]=7;
    Invalid(invalid);
    Check(ImageSize{1,1,TextureOutput::RGBA16F}.Bytes(true) == 8, "single level");
}
