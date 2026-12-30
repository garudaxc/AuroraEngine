#include "Render/TextureGen/SurfaceBaker.h"
#include "Render/MeshGen/SurfaceGraph.h"
#include "Render/Pipeline/SceneDynamicRenderer.h"
#include <cmath>
#include <fstream>

using namespace Aurora;
using namespace Aurora::MeshGen;
using namespace Aurora::TextureGen;
using nlohmann::json;

namespace
{
void Require(bool ok,const std::string& message)
{
    if (!ok) throw std::runtime_error("surface GPU: "+message);
}
std::shared_ptr<const SurfacePlan> Parse(const json& doc)
{
    ProceduralMaterialDesc desc;
    std::string error;
    if (!ParseProceduralMaterial("plate",doc,desc,error) || !desc.surface) throw std::runtime_error(error);
    return desc.surface;
}
}
void CheckSurfaceGpu(TextureGenerator& gen,const std::filesystem::path& root)
{
    std::filesystem::create_directories(root);
    SceneDynamicRenderer renderer;
    renderer.SetTextureGenerator(&gen);
    auto* baker = renderer.ResolveSurfaceBaker();
    Require(baker!=nullptr,"unavailable");
    auto material=json::parse(R"({"alpha_cutoff":0.4,"paint_tint":"#eedd44","surface_graph":{
        "schema_version":1,"width":33,"height":17,"tint_mode":"paint","emissive_format":"rgba16f",
        "outputs":{"base_color":[0.875,0.625,0.5,0.75],"paint_contribution":0.5,
        "opacity":0.75,"ao":0.25,"metallic":0.125,"roughness":0.375,
        "height":0.5,"emissive":[4.0,0.5,0.25]}}})");
    const auto plan=Parse(material);
    auto job=baker->BakeNow(plan);
    Require(job->Ready() && job->dispatches==plan->Work(),"incomplete workload");
    Require(baker->Stats()["tool_readback_bytes"]==0,"ordinary path read back");
    double maxError=0, total=0;
    size_t count=0;
    auto check=[&](Map map, std::array<float,4> expected)
    {
        const auto& size=plan->maps[size_t(map)].size;
        for (uint32_t mip=0;mip<size.Levels();++mip)
        {
            const auto raw=baker->Read(*job->visible,map,mip);
            Require(raw.size()==size_t((std::max)(1u,size.width>>mip))*(std::max)(1u,size.height>>mip)*4,
                    "odd mip dimensions");
            for (size_t i=0;i<raw.size();++i)
            {
                const double e=std::abs(double(raw[i])-std::round(expected[i%4]*255.f));
                maxError=(std::max)(maxError,e);
                total+=e;
                ++count;
            }
        }
    };
    check(Map::Base,{.875f,.625f,.5f,.5625f});
    check(Map::Orm,{.25f,.375f,.125f,.5f});
    check(Map::Normal,{.5f,.5f,1,1});
    Require(maxError<=1,"pack error "+std::to_string(maxError));
    json result, report;
    std::string error;
    auto preview=[&](const json& doc,const char* output,int level)
    {
        json request={{"material",doc},{"mip",level},{"output",output},{"uv",{{.5,.5},{1,1}}}};
        if (!renderer.PreviewTexture(request,result,error)) throw std::runtime_error(error);
        return result.at("samples")[0].at("rgba").get<std::array<float,4>>();
    };
    const auto hdr=preview(material,"emissive",5);
    Require(hdr[0]==4 && hdr[1]==.5f && hdr[2]==.25f && result.at("width")==1 && result.at("height")==1 &&
            result.at("dispatches")==0,"HDR and last mip");
    report["pure_pack"]={{"max",maxError},{"mean",total/count},{"count",count}};
    report["hdr"]=hdr;
    auto changed=material;
    changed["surface_graph"]["outputs"]["roughness"]=.9;
    auto partial=baker->BakeNow(Parse(changed));
    Require(partial->cacheHits==3 && partial->packs==1 &&
            partial->visible->Get(Map::Base)==job->visible->Get(Map::Base),"incremental ORM");
    changed["paint_tint"]="#124466";
    const auto before=baker->Stats().at("total_dispatches");
    Require(baker->BakeNow(Parse(changed))==partial && baker->Stats().at("total_dispatches")==before,"tint reuse");

    const auto ramp=json::parse(R"({"surface_graph":{"schema_version":1,"width":99,"height":17,
        "tileable":false,"nodes":{"slope":{"op":"Gradient","scale":1}},
        "outputs":{"height":"slope","base_color":"slope","opacity":"slope"},
        "normal_from_height":{"strength":2}}})");
    const auto slope=preview(ramp,"normal",0);
    Require(slope[0]<.47 && slope[2]>.96f,"slope normal");
    const auto weighted=preview(ramp,"base",6);
    Require(std::abs(weighted[0]-2.f/3)<.02f && std::abs(weighted[3]-.5f)<.02f,
            "alpha-weighted odd edge");
    report["slope"]=slope;
    report["weighted"]=weighted;
    auto clip=ramp;
    clip["alpha_cutoff"]=.75;
    auto clipJob=baker->BakeNow(Parse(clip));
    for (uint32_t mip=0;mip<4;++mip)
    {
        auto pixels=baker->Read(*clipJob->visible,Map::Base,mip);
        size_t visible=0;
        for (size_t i=3;i<pixels.size();i+=4) visible+=pixels[i]>=192;
        const double rate=double(visible)*4/pixels.size();
        Require(std::abs(rate-.25)<.06,"alpha coverage");
        report["cutout_coverage"].push_back(rate);
    }
    auto layered=SurfaceSchema().at("example");
    layered["surface_graph"]["resolution"]=256;
    auto settings=baker->Settings();
    settings.tileEdge=128;
    settings.maxDispatches=5;
    settings.previewEdge=64;
    baker->Configure(settings,false,false);
    auto paced=baker->Request(Parse(layered));
    bool sawPreview=false;
    for (int i=0;i<200 && !paced->Finished();++i)
    {
        baker->Touch(paced,1);
        baker->Advance();
        Require(baker->Stats()["frame_dispatches"]<=5,"per-frame budget");
        if (paced->visible && !paced->Ready()) sawPreview |= paced->visible->edge==64;
    }
    Require(sawPreview && paced->Ready(),"preview upgrade: "+paced->error);
    auto image=baker->Read(*paced->visible,Map::Base,0);
    report["progressive"]=paced->Describe();
    for (auto map : {Map::Base,Map::Orm,Map::Normal})
    {
        const auto raw=baker->Read(*paced->visible,map,0);
        std::ofstream out(root/(std::string("paint_")+MapNames[size_t(map)]+".rgba"),std::ios::binary);
        out.write(reinterpret_cast<const char*>(raw.data()),raw.size());
    }
    {
        SurfaceBaker fixed(gen.PackPath());
        auto direct=fixed.BakeNow(Parse(layered));
        for (auto map : {Map::Base,Map::Orm,Map::Normal})
            Require(fixed.Read(*direct->visible,map,0)==baker->Read(*paced->visible,map,0),"tile seam");
    }
    settings.maxBytes=1;
    baker->Configure(settings,false,true);
    layered["surface_graph"]["seed"]=133;
    auto denied=baker->Request(Parse(layered));
    baker->Touch(denied,0);
    baker->Advance();
    Require(denied->error.find("surface_budget_exceeded")!=std::string::npos && !denied->visible &&
            denied->dispatches==0 && image==baker->Read(*paced->visible,Map::Base,0),"budget fail closed");
    settings.maxBytes=512ull<<20;
    settings.failAfter=2;
    baker->Configure(settings,true,false);
    baker->Touch(denied,0);
    baker->Advance();
    Require(!denied->visible && denied->dispatches==2 && !denied->error.empty(),"mid-bake allocation failure");
    settings.failAfter=-1;
    baker->Configure(settings,true,false);
    Require(baker->BakeNow(denied->target)->Ready(),"explicit retry");
    report["stats"]=baker->Stats();
    std::ofstream(root/"surfaces.json")<<report.dump(2)<<'\n';
}
