#include "Render/MeshGen/ProceduralMaterial.h"
#include "Core/DeterministicRandom.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include <sstream>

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

fs::path ResolveRecipePath(const std::string& recipe)
{
    if (recipe.empty())
        return {};
    fs::path direct = fs::u8path(recipe);
    if (fs::exists(direct) && fs::is_regular_file(direct))
        return direct;
    const fs::path dir = FindTextureRecipeDirectory();
    if (!dir.empty())
    {
        fs::path c1 = dir / (recipe + ".json");
        if (fs::exists(c1) && fs::is_regular_file(c1))
            return c1;
        fs::path c2 = dir / recipe;
        if (fs::exists(c2) && fs::is_regular_file(c2))
            return c2;
    }
    return {};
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

bool LoadChannelJson(const json& rawDoc, const std::string& channelName,
    std::uint32_t defaultRes, std::uint32_t defaultSeed, bool defaultTileable,
    TextureOutput format, bool isNormalChannel,
    ProceduralTextureChannel& outChannel, std::string& error)
{
    try
    {
        json spec = rawDoc;
        if (spec.is_string())
            spec = json{{"recipe", spec.get<std::string>()}};
        if (!spec.is_object())
        {
            error = "Texture channel '" + channelName + "' must be an object or recipe name string.";
            return false;
        }

        const std::uint32_t width = spec.value("width", spec.value("resolution", defaultRes));
        const std::uint32_t height = spec.value("height", spec.value("resolution", defaultRes));
        if (width < 16 || height < 16 || width > 2048 || height > 2048)
        {
            error = "Texture channel '" + channelName + "' resolution must be in [16, 2048].";
            return false;
        }
        const std::uint32_t seed = spec.value("seed", defaultSeed);
        const bool tileable = spec.value("tileable", defaultTileable);

        json graphDoc;
        std::string label;
        if (isNormalChannel && spec.contains("from_height"))
        {
            const json& fh = spec["from_height"];
            if (!fh.is_object())
            {
                error = "normal.from_height must be an object.";
                return false;
            }
            json srcNodes;
            std::string srcOutput;
            if (fh.contains("recipe") && fh["recipe"].is_string())
            {
                const std::string rName = fh["recipe"].get<std::string>();
                const fs::path p = ResolveRecipePath(rName);
                if (p.empty())
                {
                    error = "Unknown texture recipe in normal.from_height: " + rName;
                    return false;
                }
                std::string text;
                if (!ReadFileText(p, text, error))
                    return false;
                const json parsed = json::parse(text);
                srcNodes = parsed.at("nodes");
                srcOutput = fh.value("output_node", parsed.at("output").get<std::string>());
                label = "normal(" + rName + ":" + srcOutput + ")";
            }
            else if (fh.contains("graph") && fh["graph"].is_object())
            {
                srcNodes = fh["graph"].at("nodes");
                srcOutput = fh.value("output_node", fh["graph"].at("output").get<std::string>());
                label = "normal(inline:" + srcOutput + ")";
            }
            else
            {
                error = "normal.from_height requires 'recipe' or 'graph'.";
                return false;
            }
            if (!PruneGraphJson(srcNodes, srcOutput, graphDoc, error))
                return false;
            const std::string nrmId = "__normal_from_height__";
            graphDoc["nodes"][nrmId] = json{
                {"op", "NormalFromHeight"},
                {"source", srcOutput},
                {"strength", spec.value("strength", 2.5)},
                {"mode", spec.value("mode", std::string("tangent_signed"))},
                {"flip_y", spec.value("flip_y", false)},
            };
            graphDoc["output"] = nrmId;
        }
        else if (spec.contains("recipe") && spec["recipe"].is_string())
        {
            const std::string rName = spec["recipe"].get<std::string>();
            const fs::path p = ResolveRecipePath(rName);
            if (p.empty())
            {
                error = "Unknown texture recipe for channel '" + channelName + "': " + rName;
                return false;
            }
            std::string text;
            if (!ReadFileText(p, text, error))
                return false;
            graphDoc = json::parse(text);
            if (spec.contains("output_node") && spec["output_node"].is_string())
            {
                if (!PruneGraphJson(graphDoc.at("nodes"), spec["output_node"].get<std::string>(), graphDoc, error))
                    return false;
            }
            label = rName;
        }
        else if (spec.contains("graph") && spec["graph"].is_object())
        {
            graphDoc = spec["graph"];
            label = "inline";
        }
        else if (spec.contains("nodes") && spec.contains("output"))
        {
            graphDoc = json{{"nodes", spec["nodes"]}, {"output", spec["output"]}};
            label = "inline";
        }
        else
        {
            error = "Texture channel '" + channelName + "' requires 'recipe', 'graph', or nodes+output.";
            return false;
        }

        // Optional remap [low, high] via Levels for scalar channels like roughness/ao/metallic.
        if (spec.contains("range") && spec["range"].is_array() && spec["range"].size() == 2 &&
            IsFiniteNumber(spec["range"][0]) && IsFiniteNumber(spec["range"][1]))
        {
            const double lo = spec["range"][0].get<double>();
            const double hi = spec["range"][1].get<double>();
            const std::string curOut = graphDoc.at("output").get<std::string>();
            // Map input [0,1] into [lo,hi] via Levels inverted clamp trick? No: Levels maps [low,high]->[0,1].
            // For narrowing roughness directly, store target range via material factor when hi > lo.
            // Here support contrast shaping when "levels" is given instead of range.
            (void)lo; (void)hi; (void)curOut;
        }

        TextureGraph graph = TextureGraph::FromJson(graphDoc.dump());
        (void)graph.Validate(tileable);
        outChannel.graph = std::move(graph);
        outChannel.width = width;
        outChannel.height = height;
        outChannel.seed = seed;
        outChannel.tileable = tileable;
        outChannel.format = format;
        outChannel.sourceLabel = std::move(label);
        return true;
    }
    catch (const std::exception& e)
    {
        error = "Texture channel '" + channelName + "': " + e.what();
        return false;
    }
}

bool LooksLikeSingleMaterial(const json& doc)
{
    if (!doc.is_object())
        return false;
    for (const char* k : {"base_color", "metallic", "roughness", "emissive", "alpha_cutoff",
                          "textures", "shared_graph"})
    {
        if (doc.contains(k))
            return true;
    }
    return false;
}

} // namespace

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
        candidates.push_back(exeDir / "texturegen");
        candidates.push_back(exeDir / "assets" / "texturegen");
        candidates.push_back(exeDir / ".." / ".." / "dev" / "data" / "texturegen");
        candidates.push_back(exeDir / ".." / ".." / ".." / "dev" / "data" / "texturegen");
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

bool ParseProceduralMaterial(const std::string& slotName,
    const json& doc,
    ProceduralMaterialDesc& outDesc,
    std::string& error)
{
    if (!doc.is_object())
    {
        error = "Material '" + slotName + "' must be a JSON object.";
        return false;
    }
    outDesc = ProceduralMaterialDesc{};
    outDesc.name = slotName.empty() ? std::string("default") : slotName;

    const bool hasBaseColorFactor = doc.contains("base_color");
    const bool hasMetallicFactor = doc.contains("metallic");
    const bool hasRoughnessFactor = doc.contains("roughness");
    const bool hasEmissiveFactor = doc.contains("emissive");
    if (hasBaseColorFactor && !ReadVec4Or3(doc["base_color"], outDesc.baseColor, error, "base_color"))
        return false;
    if (hasMetallicFactor)
    {
        if (!IsFiniteNumber(doc["metallic"])) { error = "metallic must be a number."; return false; }
        outDesc.metallic = std::clamp(doc["metallic"].get<float>(), 0.0f, 1.0f);
    }
    if (hasRoughnessFactor)
    {
        if (!IsFiniteNumber(doc["roughness"])) { error = "roughness must be a number."; return false; }
        outDesc.roughness = std::clamp(doc["roughness"].get<float>(), 0.04f, 1.0f);
    }
    if (hasEmissiveFactor && !ReadVec3(doc["emissive"], outDesc.emissive, error, "emissive"))
        return false;
    if (doc.contains("alpha_cutoff"))
    {
        if (!IsFiniteNumber(doc["alpha_cutoff"])) { error = "alpha_cutoff must be a number."; return false; }
        outDesc.alphaCutoff = std::clamp(doc["alpha_cutoff"].get<float>(), 0.0f, 1.0f);
    }

    // 1. Explicit per-channel textures block
    if (doc.contains("textures"))
    {
        const json& tex = doc["textures"];
        if (!tex.is_object())
        {
            error = "Material '" + slotName + "': 'textures' must be an object.";
            return false;
        }
        const std::uint32_t defRes = tex.value("resolution", 512u);
        const std::uint32_t defSeed = tex.value("seed", 42u);
        const bool defTile = tex.value("tileable", true);

        auto loadOpt = [&](const char* key, TextureOutput fmt, bool isNrm,
            std::optional<ProceduralTextureChannel>& dst) -> bool {
            if (!tex.contains(key))
                return true;
            ProceduralTextureChannel ch;
            if (!LoadChannelJson(tex[key], key, defRes, defSeed, defTile, fmt, isNrm, ch, error))
                return false;
            dst = std::move(ch);
            return true;
        };

        if (!loadOpt("base_color", TextureOutput::RGBA8, false, outDesc.baseColorTex)) return false;
        if (!loadOpt("normal", TextureOutput::RGBA16F, true, outDesc.normalTex)) return false;
        if (!loadOpt("roughness", TextureOutput::RGBA8, false, outDesc.roughnessTex)) return false;
        if (!loadOpt("metallic", TextureOutput::RGBA8, false, outDesc.metallicTex)) return false;
        if (!loadOpt("ao", TextureOutput::RGBA8, false, outDesc.aoTex)) return false;
        if (!loadOpt("emissive", TextureOutput::RGBA16F, false, outDesc.emissiveTex)) return false;
        if (!loadOpt("opacity", TextureOutput::RGBA8, false, outDesc.opacityTex)) return false;
    }

    // 2. Shared single-graph multi-channel sugar (pixel-exact alignment across PBR channels).
    if (doc.contains("shared_graph"))
    {
        const json& sg = doc["shared_graph"];
        if (!sg.is_object() || !sg.contains("outputs") || !sg["outputs"].is_object())
        {
            error = "Material '" + slotName + "': shared_graph requires 'outputs' object.";
            return false;
        }
        json srcNodes;
        std::string recipeLabel = "shared_graph";
        if (sg.contains("recipe") && sg["recipe"].is_string())
        {
            const std::string rName = sg["recipe"].get<std::string>();
            const fs::path p = ResolveRecipePath(rName);
            if (p.empty())
            {
                error = "Unknown recipe in shared_graph: " + rName;
                return false;
            }
            std::string text;
            if (!ReadFileText(p, text, error))
                return false;
            const json parsed = json::parse(text);
            srcNodes = parsed.at("nodes");
            recipeLabel = "shared(" + rName + ")";
        }
        else if (sg.contains("nodes") && sg["nodes"].is_object())
        {
            srcNodes = sg["nodes"];
        }
        else
        {
            error = "shared_graph requires 'nodes' or 'recipe'.";
            return false;
        }

        const std::uint32_t res = sg.value("resolution", 512u);
        const std::uint32_t seed = sg.value("seed", 42u);
        const bool tileable = sg.value("tileable", true);
        const double normalStrength = sg.value("normal_strength", 2.5);
        const bool flipY = sg.value("flip_y", false);
        const json& outputs = sg["outputs"];

        auto compileOut = [&](const char* key, TextureOutput fmt, bool makeNormal,
            std::optional<ProceduralTextureChannel>& dst) -> bool {
            if (!outputs.contains(key) || !outputs[key].is_string())
                return true;
            const std::string nodeName = outputs[key].get<std::string>();
            json pruned;
            if (!PruneGraphJson(srcNodes, nodeName, pruned, error))
                return false;
            if (makeNormal)
            {
                const std::string nrmId = "__normal_from_height__";
                pruned["nodes"][nrmId] = json{
                    {"op", "NormalFromHeight"},
                    {"source", nodeName},
                    {"strength", normalStrength},
                    {"mode", "tangent_signed"},
                    {"flip_y", flipY},
                };
                pruned["output"] = nrmId;
            }
            try
            {
                TextureGraph g = TextureGraph::FromJson(pruned.dump());
                (void)g.Validate(tileable);
                ProceduralTextureChannel ch;
                ch.graph = std::move(g);
                ch.width = res;
                ch.height = res;
                ch.seed = seed;
                ch.tileable = tileable;
                ch.format = fmt;
                ch.sourceLabel = recipeLabel + ":" + nodeName;
                dst = std::move(ch);
                return true;
            }
            catch (const std::exception& e)
            {
                error = std::string("shared_graph.") + key + ": " + e.what();
                return false;
            }
        };

        if (!compileOut("base_color", TextureOutput::RGBA8, false, outDesc.baseColorTex)) return false;
        if (!compileOut("height", TextureOutput::RGBA16F, true, outDesc.normalTex)) return false;
        if (!compileOut("normal", TextureOutput::RGBA16F, false, outDesc.normalTex)) return false;
        if (!compileOut("roughness", TextureOutput::RGBA8, false, outDesc.roughnessTex)) return false;
        if (!compileOut("metallic", TextureOutput::RGBA8, false, outDesc.metallicTex)) return false;
        if (!compileOut("ao", TextureOutput::RGBA8, false, outDesc.aoTex)) return false;
        if (!compileOut("emissive", TextureOutput::RGBA16F, false, outDesc.emissiveTex)) return false;
        if (!compileOut("opacity", TextureOutput::RGBA8, false, outDesc.opacityTex)) return false;
    }

    // When a PBR texture channel is bound without an explicit scalar multiplier, default to 1.0
    // so textures are never darkened to 0.8 / 0.0 / 0.5 by default factors.
    if (outDesc.baseColorTex && !hasBaseColorFactor)
        outDesc.baseColor = Vector4f(1.0f, 1.0f, 1.0f, 1.0f);
    if (outDesc.metallicTex && !hasMetallicFactor)
        outDesc.metallic = 1.0f;
    if (outDesc.roughnessTex && !hasRoughnessFactor)
        outDesc.roughness = 1.0f;
    if (outDesc.emissiveTex && !hasEmissiveFactor)
        outDesc.emissive = Vector3f::ONE;

    return true;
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

bool ValidateProceduralMaterials(const json& doc, std::string& error, std::size_t* outTotalDispatches)
{
    ProceduralMaterialSet set;
    if (!ParseProceduralMaterialSet(doc, set, error))
        return false;
    std::size_t total = 0;
    auto countOpt = [&](const std::optional<ProceduralTextureChannel>& ch) {
        if (ch)
            total += ch->graph.Validate(ch->tileable);
    };
    for (const auto& [_, mat] : set.slots)
    {
        countOpt(mat.baseColorTex);
        countOpt(mat.normalTex);
        countOpt(mat.roughnessTex);
        countOpt(mat.metallicTex);
        countOpt(mat.aoTex);
        countOpt(mat.emissiveTex);
        countOpt(mat.opacityTex);
    }
    if (outTotalDispatches)
        *outTotalDispatches = total;
    return true;
}

bool ValidateTextureGraphRequest(const json& doc, bool tileable, std::size_t& outDispatches, std::string& error)
{
    outDispatches = 0;
    try
    {
        json graphDoc;
        if (doc.contains("recipe") && doc["recipe"].is_string())
        {
            const std::string rName = doc["recipe"].get<std::string>();
            const fs::path p = ResolveRecipePath(rName);
            if (p.empty())
            {
                error = "Unknown texture recipe: " + rName;
                return false;
            }
            std::string text;
            if (!ReadFileText(p, text, error))
                return false;
            graphDoc = json::parse(text);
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
        TextureGraph g = TextureGraph::FromJson(graphDoc.dump());
        outDispatches = g.Validate(tileable);
        return true;
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }
}

} // namespace Aurora::MeshGen
