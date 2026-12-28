#include "Render/MeshGen/ProceduralMaterial.h"
#include "Render/TextureGen/TextureGraphSchema.h"
#include "SurfaceGraph.h"
#include "Core/DeterministicRandom.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

namespace Aurora::MeshGen
{
namespace
{

using nlohmann::json;
namespace fs = std::filesystem;

bool IsFiniteNumber(const json& v)
{
    return v.is_number() && std::isfinite(v.get<double>());
}

std::uint32_t UnsignedField(const json& doc, const char* field, std::uint32_t fallback,
    std::uint32_t minVal, std::uint32_t maxVal)
{
    if (!doc.contains(field))
        return fallback;
    const auto& value = doc[field];
    if (!value.is_number_integer() || value < minVal || value > maxVal)
        throw std::invalid_argument(std::string(field) + " must be an integer in [" +
            std::to_string(minVal) + ", " + std::to_string(maxVal) + "].");
    return value.get<std::uint32_t>();
}

bool ReadVec3(const json& v, Vector3f& out, std::string& error, const char* field)
{
    if (!v.is_array() || v.size() != 3 || !IsFiniteNumber(v[0]) || !IsFiniteNumber(v[1]) || !IsFiniteNumber(v[2]))
    {
        error = std::string("Material field '") + field + "' must be an array of 3 numbers.";
        return false;
    }
    out = Vector3f(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
    return true;
}

bool ReadVec4Or3(const json& v, Vector4f& out, std::string& error, const char* field)
{
    if (!v.is_array() || (v.size() != 3 && v.size() != 4))
    {
        error = std::string("Material field '") + field + "' must be an array of 3 or 4 numbers.";
        return false;
    }
    for (const auto& e : v)
    {
        if (!IsFiniteNumber(e))
        {
            error = std::string("Material field '") + field + "' must contain finite numbers.";
            return false;
        }
    }
    out = Vector4f(v[0].get<float>(), v[1].get<float>(), v[2].get<float>(),
        v.size() == 4 ? v[3].get<float>() : 1.0f);
    return true;
}

bool ReadFileText(const fs::path& p, std::string& out, std::string& error)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
    {
        error = "Cannot open texture recipe file: " + p.u8string();
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

// Introspection must never expose arbitrary local file contents to read-only sessions.
json ReadBuiltinRecipe(const std::string& recipe)
{
    if (recipe.empty() || recipe.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
        std::string::npos)
        throw std::invalid_argument("Expected a built-in texture recipe name.");
    const auto dir = FindTextureRecipeDirectory();
    std::string text, error;
    if (dir.empty() || !ReadFileText(dir / (recipe + ".json"), text, error))
        throw std::invalid_argument("Unknown built-in texture recipe: " + recipe);
    return json::parse(text);
}

// Keep only nodes reachable from `output` so shared_graph outputs compile to minimal subgraphs.
bool PruneGraphJson(const json& allNodes, const std::string& output, json& outDoc, std::string& error)
{
    if (!allNodes.is_object() || !allNodes.contains(output))
    {
        error = "Texture graph output node not found: " + output;
        return false;
    }
    std::set<std::string> visited;
    std::vector<std::string> stack{output};
    while (!stack.empty())
    {
        const std::string cur = stack.back();
        stack.pop_back();
        if (!visited.insert(cur).second)
            continue;
        if (!allNodes.contains(cur) || !allNodes[cur].is_object())
        {
            error = "Missing or invalid texture graph node: " + cur;
            return false;
        }
        const json& n = allNodes[cur];
        for (const char* refKey : {"source", "field", "base", "layer", "mask"})
        {
            if (n.contains(refKey) && n[refKey].is_string())
                stack.push_back(n[refKey].get<std::string>());
        }
    }
    json prunedNodes = json::object();
    for (const auto& id : visited)
        prunedNodes[id] = allNodes[id];
    outDoc = json{{"nodes", std::move(prunedNodes)}, {"output", output}};
    return true;
}

} // namespace

bool LooksLikeSingleMaterial(const json& doc)
{
    if (!doc.is_object())
        return false;
    for (const char* k : {"base_color", "metallic", "roughness", "emissive", "alpha_cutoff",
                          "textures", "shared_graph", "surface_graph", "paint_tint", "geometry_effects"})
    {
        if (doc.contains(k))
            return true;
    }
    return false;
}


json BuiltinTextureRecipe(const std::string& name) { return ReadBuiltinRecipe(name); }

fs::path FindTextureRecipeDirectory()
{
    std::vector<fs::path> candidates;
    std::error_code ec;
    const fs::path cwd = fs::current_path(ec);
    if (!ec)
    {
        candidates.push_back(cwd / "dev" / "data" / "texturegen");
        candidates.push_back(cwd.parent_path() / "dev" / "data" / "texturegen");
        candidates.push_back(cwd.parent_path().parent_path() / "dev" / "data" / "texturegen");
    }
    fs::path exeDir;
#if defined(_WIN32)
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD len = ::GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    if (len > 0 && len < sizeof(buf) / sizeof(buf[0]))
        exeDir = fs::path(buf).parent_path();
#endif
    if (!exeDir.empty())
    {
        if (fs::is_regular_file(exeDir / "scene-package.json",ec))
            return exeDir / "texturegen";
        candidates.push_back(exeDir / "texturegen");
        candidates.push_back(exeDir / "assets" / "texturegen");
        candidates.push_back(exeDir / ".." / ".." / "dev" / "data" / "texturegen");
        candidates.push_back(exeDir / ".." / ".." / ".." / "dev" / "data" / "texturegen");
        // CTest may launch from intermediate/windows/Vulkan/<Config>.
        candidates.push_back(exeDir / ".." / ".." / ".." / ".." / "dev" / "data" / "texturegen");
    }
    for (const auto& c : candidates)
    {
        if (fs::exists(c, ec) && fs::is_directory(c, ec) && fs::exists(c / "bricks.json", ec))
            return fs::weakly_canonical(c, ec);
    }
    return {};
}

std::vector<TextureRecipeInfo> ListBuiltinTextureRecipes()
{
    std::vector<TextureRecipeInfo> out;
    const fs::path dir = FindTextureRecipeDirectory();
    if (dir.empty())
        return out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec))
    {
        if (!entry.is_regular_file(ec) || entry.path().extension() != ".json")
            continue;
        std::string text, err;
        if (!ReadFileText(entry.path(), text, err))
            continue;
        try
        {
            const json doc = json::parse(text);
            if (!doc.is_object() || !doc.contains("nodes") || !doc.contains("output"))
                continue;
            TextureRecipeInfo info;
            info.name = entry.path().stem().u8string();
            info.path = entry.path();
            info.outputNode = doc.at("output").get<std::string>();
            info.nodeCount = doc.at("nodes").size();
            out.push_back(std::move(info));
        }
        catch (const std::exception&)
        {
        }
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    return out;
}

json DescribeTextureSchema(bool full, const std::string& recipe, const std::string& op)
{
    static const json base = json::parse(R"({
        "max_nodes":512, "external_inputs_supported":true,
        "material_channels":["base_color","normal","metallic","roughness","ao","opacity","emissive"],
        "preview":{"default_resolution":256,"min_resolution":1,"max_resolution":2048,
            "seed":42,"tileable":false,"channels":["auto","rgba","rgb","r","g","b","a"],
            "max_uv_samples":64,"max_pixel_dispatches":134217728}
    })");
    json result = base;
    result["operators"] = DescribeTextureOperators(full && recipe.empty(), op);
    result["surface_graph"] = SurfaceSchema();
    if (!recipe.empty())
    {
        auto doc = ReadBuiltinRecipe(recipe);
        auto graph = TextureGraph::FromJson(doc.dump());
        result["recipe"] = {{"name", recipe}, {"output", graph.OutputName()}, {"required_inputs", graph.RequiredInputs()},
            {"dispatches", graph.Validate()}, {"graph", std::move(doc)}};
    }
    else if (op.empty())
    {
        auto& names = result["recipes"] = json::array();
        for (const auto& item : ListBuiltinTextureRecipes())
            names.push_back(item.name);
    }
    if (full && recipe.empty() && op.empty())
    {
        static const json material = json::parse(R"({
            "resolution":512,"min_resolution":16,"max_resolution":2048,"seed":42,"tileable":true,
            "shared_graph_example":{"recipe":"rock",
                "outputs":{"base_color":"surface","height":"stone","roughness":"noise"}}
        })");
        result["material"] = material;
    }
    return result;
}

TexturePreviewRequest ParseTexturePreview(const json& doc)
{
    if (!doc.is_object() || doc.contains("graph")+doc.contains("recipe")+doc.contains("material")!=1)
        throw std::invalid_argument("Specify exactly one graph, recipe or material.");
    for (const auto* key : {"tileable", "measure_gpu"})
        if (doc.contains(key) && !doc.at(key).is_boolean())
            throw std::invalid_argument(std::string(key) + " must be a boolean.");
    for (const auto* key : {"recipe", "graph_node", "channel", "path"})
        if (doc.contains(key) && (!doc.at(key).is_string() || doc.at(key).get_ref<const std::string&>().empty()))
            throw std::invalid_argument(std::string(key) + " must be a nonempty string.");
    if (doc.contains("graph") && !doc.at("graph").is_object())
        throw std::invalid_argument("graph must be a TextureGraph object.");
    TexturePreviewRequest request;
    auto& p = request.params;
    const auto size = UnsignedField(doc, "resolution", 256, 1, 2048);
    p.width = UnsignedField(doc, "width", size, 1, 2048);
    p.height = UnsignedField(doc, "height", size, 1, 2048);
    p.seed = UnsignedField(doc, "seed", 42, 0, UINT32_MAX);
    p.tileable = doc.value("tileable", false);
    p.measureGpu = doc.value("measure_gpu", false);
    request.channel = doc.value("channel", std::string("auto"));
    if (request.channel != "auto" && request.channel != "rgba" && request.channel != "rgb" &&
        request.channel != "r" && request.channel != "g" && request.channel != "b" && request.channel != "a")
        throw std::invalid_argument("Expected channel auto, rgba, rgb, r, g, b or a.");
    if (doc.contains("path"))
    {
        const auto path = doc.at("path").get<std::string>();
        request.path = fs::u8path(path);
        auto extension = request.path.extension().u8string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (path.find('\0') != std::string::npos || extension != ".png")
            throw std::invalid_argument("Texture preview path must end in .png.");
        if (fs::exists(request.path) && !fs::is_regular_file(request.path))
            throw std::invalid_argument("Texture preview path must be a regular file.");
    }
    if (doc.contains("uv"))
    {
        const auto& uv = doc.at("uv");
        if (!uv.is_array() || uv.empty() || uv.size() > 64)
            throw std::invalid_argument("Expected 1..64 UV pairs.");
        for (const auto& point : uv)
        {
            if (!point.is_array() || point.size() != 2 || !IsFiniteNumber(point[0]) || !IsFiniteNumber(point[1]) ||
                point[0] < 0 || point[0] > 1 || point[1] < 0 || point[1] > 1)
                throw std::invalid_argument("Expected [u, v] in [0, 1].");
            request.uv.emplace_back(point[0].get<double>(), point[1].get<double>());
        }
    }
    if (request.path.empty() && request.uv.empty())
        throw std::invalid_argument("Texture preview requires path or uv.");
    if (doc.contains("material"))
    {
        using namespace TextureGen;
        for (const auto* field : {"resolution","width","height","seed","tileable","measure_gpu"})
            if (doc.contains(field)) throw std::invalid_argument(std::string("Material defines its own ")+field);
        ProceduralMaterialDesc desc;
        std::string error;
        if (!ParseProceduralMaterial("preview",doc.at("material"),desc,error)) throw std::invalid_argument(error);
        if (!desc.surface) throw std::invalid_argument("Material has no texture outputs");
        request.surface = desc.surface;
        if (doc.contains("graph_node"))
        {
            auto branch = desc.surface->Branch(doc.at("graph_node").get<std::string>());
            request.surface = std::make_shared<SurfacePlan>(std::move(branch));
        }
        auto name = doc.value("output",request.surface->Has("base_color") ? "base" :
                             request.surface->Has("normal") ? "normal" :
                             request.surface->maps[size_t(Map::Orm)].Active() ? "orm" : "emissive");
        const std::map<std::string,std::pair<Map,const char*>> names{
            {"base",{Map::Base,"auto"}},{"base_color",{Map::Base,"auto"}},{"opacity",{Map::Base,"a"}},
            {"normal",{Map::Normal,"rgb"}},{"orm",{Map::Orm,"rgb"}},{"ao",{Map::Orm,"r"}},
            {"roughness",{Map::Orm,"g"}},{"metallic",{Map::Orm,"b"}},{"paint_contribution",{Map::Orm,"a"}},
            {"emissive",{Map::Emissive,"auto"}}};
        auto found = names.find(name);
        if (found==names.end()) throw std::invalid_argument("Unknown physical output "+name);
        request.output = found->second.first;
        if (request.channel=="auto") request.channel = found->second.second;
        const auto& map = request.surface->maps[size_t(request.output)];
        if (!map.Active()) throw std::invalid_argument("Unbound physical output "+name);
        request.mip = UnsignedField(doc,"mip",0,0,map.size.Levels()-1);
        p.width = (std::max)(1u,map.size.width>>request.mip);
        p.height = (std::max)(1u,map.size.height>>request.mip);
        p.format = map.size.format;
        return request;
    }
    if (doc.contains("output") || doc.contains("mip"))
        throw std::invalid_argument("output and mip require a material");
    const json source = doc.contains("graph") ? doc.at("graph") : ReadBuiltinRecipe(doc.at("recipe").get<std::string>());
    const auto& nodes = source.at("nodes");
    if (!nodes.is_object() || nodes.empty() || nodes.size() > 512)
        throw std::invalid_argument("Expected 1..512 texture nodes.");
    const auto node = doc.contains("graph_node") ? doc.at("graph_node").get<std::string>() :
        source.at("output").get<std::string>();
    json pruned;
    std::string error;
    if (!PruneGraphJson(nodes, node, pruned, error))
        throw std::invalid_argument(error);
    request.graph = TextureGraph::FromJson(pruned.dump());
    const auto dispatches = request.graph.Validate(p.tileable);
    if (dispatches * static_cast<std::uint64_t>(p.width) * p.height > 134217728)
        throw std::invalid_argument("Texture preview exceeds 134217728 pixels across passes. Reduce resolution.");
    p.format = request.graph.IsSignedNormalOutput() ? TextureOutput::RGBA16F : TextureOutput::RGBA8;
    return request;
}

bool ParseProceduralMaterial(const std::string& slotName,
    const json& doc,
    ProceduralMaterialDesc& outDesc,
    std::string& error)
try
{
    if (!doc.is_object())
    {
        error = "Material '" + slotName + "' must be a JSON object.";
        return false;
    }
    outDesc = ProceduralMaterialDesc{};
    outDesc.name = slotName.empty() ? std::string("default") : slotName;

    const bool hasBaseColorFactor = doc.contains("base_color");
    const bool hasEmissiveFactor = doc.contains("emissive");
    if (hasBaseColorFactor && !ReadVec4Or3(doc["base_color"], outDesc.baseColor, error, "base_color"))
        return false;
    if (hasBaseColorFactor)
        for (const auto& value:doc.at("base_color"))
            if (value<0 || value>1) throw std::invalid_argument("base_color outside [0,1]");
    outDesc.metallic=SurfaceNumber(doc,"metallic",outDesc.metallic);
    outDesc.roughness=(std::max)(.04f,SurfaceNumber(doc,"roughness",outDesc.roughness));
    outDesc.alphaCutoff=SurfaceNumber(doc,"alpha_cutoff",outDesc.alphaCutoff);
    if (hasEmissiveFactor)
    {
        if (!ReadVec3(doc["emissive"],outDesc.emissive,error,"emissive")) return false;
        for (const auto& value:doc.at("emissive"))
            if (value<0 || value>65504) throw std::invalid_argument("emissive outside [0,65504]");
    }
    CompileSurface(doc,outDesc);
    return true;
}
catch (const std::exception& e)
{
    error = "Material '" + slotName + "': " + e.what();
    return false;
}

bool ParseProceduralMaterialSet(const json& doc, ProceduralMaterialSet& outSet, std::string& error)
{
    outSet = ProceduralMaterialSet{};
    if (doc.is_null() || (doc.is_object() && doc.empty()))
        return true;
    if (!doc.is_object())
    {
        error = "Procedural materials definition must be a JSON object.";
        return false;
    }
    if (LooksLikeSingleMaterial(doc))
    {
        ProceduralMaterialDesc desc;
        if (!ParseProceduralMaterial("default", doc, desc, error))
            return false;
        outSet.slots.emplace("default", std::move(desc));
    }
    else
    {
        for (auto it = doc.begin(); it != doc.end(); ++it)
        {
            ProceduralMaterialDesc desc;
            if (!ParseProceduralMaterial(it.key(), it.value(), desc, error))
                return false;
            outSet.slots.emplace(it.key(), std::move(desc));
        }
    }
    outSet.contentHash = HashString64(doc.dump());
    return true;
}

bool ValidateProceduralMaterials(const json& doc, std::string& error, std::size_t* outTotalDispatches,
    std::vector<std::string>* requiredInputs, json* plans, bool full, std::vector<std::string>* missingInputs)
{
    ProceduralMaterialSet set;
    if (!ParseProceduralMaterialSet(doc, set, error)) return false;
    size_t total=0;
    std::set<std::string> required,missing;
    if(plans) *plans=json::object();
    for (const auto& [slot, mat] : set.slots)
    {
        if(!mat.surface) continue;
        const auto& plan=*mat.surface;
        total+=plan.Work();
        required.insert(plan.required.begin(),plan.required.end());
        missing.insert(plan.missing.begin(),plan.missing.end());
        if(plans)
        {
            auto& entry=(*plans)[slot]=plan.Describe(full);
            for (const auto& [name,variant]:mat.variants)
                if (variant->surface) entry["variants"][name]=variant->surface->Describe(full);
        }
    }
    if(outTotalDispatches) *outTotalDispatches=total;
    if(requiredInputs) requiredInputs->assign(required.begin(),required.end());
    if(missingInputs) missingInputs->assign(missing.begin(),missing.end());
    if(!missingInputs && !requiredInputs && !missing.empty())
    {
        error="missing material inputs: "+json(missing).dump();
        return false;
    }
    return true;
}

bool ValidateTextureGraphRequest(const json& doc, bool tileable, std::size_t& outDispatches, std::string& error,
    std::vector<std::string>* requiredInputs)
{
    outDispatches = 0;
    if (requiredInputs)
        requiredInputs->clear();
    try
    {
        json graphDoc;
        if (doc.contains("recipe") && doc["recipe"].is_string())
        {
            const std::string rName = doc["recipe"].get<std::string>();
            graphDoc = ReadBuiltinRecipe(rName);
        }
        else if (doc.contains("graph") && doc["graph"].is_object())
        {
            graphDoc = doc["graph"];
        }
        else if (doc.contains("nodes") && doc.contains("output"))
        {
            graphDoc = doc;
        }
        else
        {
            error = "Expected 'recipe', 'graph', or TextureGraph with 'nodes' and 'output'.";
            return false;
        }
        if (doc.contains("graph_node") &&
            !PruneGraphJson(graphDoc.at("nodes"), doc.at("graph_node").get<std::string>(), graphDoc, error))
            return false;
        TextureGraph g = TextureGraph::FromJson(graphDoc.dump());
        outDispatches = g.Validate(tileable);
        if (requiredInputs)
            *requiredInputs = g.RequiredInputs();
        return true;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }
}

} // namespace Aurora::MeshGen
