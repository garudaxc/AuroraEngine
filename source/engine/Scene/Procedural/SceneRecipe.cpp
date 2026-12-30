#include "Scene/Procedural/SceneRecipe.h"

#include "Core/DeterministicRandom.h"
#include "Render/MeshGen/ProceduralMaterial.h"
#include "Resource/AssetCatalog.h"
#include "Scene/ParticleEffect.h"
#include "Scene/TerrainComponent.h"

#define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include "tiny_gltf.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace Aurora
{
std::filesystem::path ResolveEffectMaskFile(const std::filesystem::path& directory, const std::string& name)
{
    namespace fs = std::filesystem;
    const auto path = fs::u8path(name);
    if (directory.empty() || name.empty() || path.has_root_path() ||
        name.find_first_of(":\\") != std::string::npos || name.find('\0') != std::string::npos)
        throw std::runtime_error("Expected a mask path relative to the effect asset directory");
    for (const auto& part : path)
        if (part == ".." || part == ".")
            throw std::runtime_error("Invalid effect mask path segment");
    std::error_code ec;
    const auto root = fs::canonical(directory, ec);
    if (ec) throw std::runtime_error("Effect asset directory unavailable");
    const auto target = fs::canonical(root / path, ec);
    if (ec) throw std::runtime_error("Missing effect mask " + name);
    const auto relative = target.lexically_relative(root);
    if (relative.empty() || *relative.begin() == ".." || !fs::is_regular_file(target, ec))
        throw std::runtime_error("Mask is not a file inside the effect asset directory");
    return target;
}

namespace
{
using nlohmann::json;
namespace fs = std::filesystem;

// Bump for incompatible changes to generation algorithms or seed interpretation.
constexpr int kGeneratorVersion = 1;

std::string Hex(std::uint64_t value)
{
    std::ostringstream s;
    s << std::hex << std::setfill('0') << std::setw(16) << value;
    return s.str();
}

const json& Field(const json& value, const char* key)
{
    static const json empty;
    const auto it = value.find(key);
    return it == value.end() ? empty : *it;
}

// Hash one section at a time to avoid making a deep copy of large scene documents.
std::string SourceHash(const json& scene, json& sections)
{
    std::uint64_t hash = 0;
    for (const auto& item : scene.items())
    {
        if (item.key() == "scene_recipe") continue;
        const auto fingerprint = HashString64(item.value().dump());
        sections[item.key()] = Hex(fingerprint);
        hash = HashSeed64(hash, HashString64(item.key()));
        hash = HashSeed64(hash, fingerprint);
    }
    return Hex(hash);
}

struct Inputs
{
    json files = json::array();
    json catalog = json::object();
    std::set<fs::path> seen;
    std::set<std::string> materials;
    std::set<std::string> effects;
    std::map<fs::path, json> recipeNodes;
    const json& assets;
    const fs::path& effectDirectory;

    Inputs(const json& scene, const fs::path& directory)
        : assets(Field(scene, "procedural_assets")), effectDirectory(directory) {}

    // Same FNV-1a + SplitMix64 checksum as HashString64, streamed for large models.
    // Only the source document and trusted host bindings can supply paths here.
    bool File(const fs::path& path, const std::string& owner, const std::string& label = {})
    {
        std::error_code ec;
        if (path.empty() || path.u8string().find('\0') != std::string::npos ||
            !fs::is_regular_file(path, ec))
            throw std::runtime_error(owner + ": missing input file " + path.u8string());
        if (!seen.insert(fs::absolute(path).lexically_normal()).second) return false;
        std::ifstream stream(path, std::ios::binary);
        if (!stream) throw std::runtime_error(owner + ": cannot open " + path.u8string());
        std::uint64_t hash = 14695981039346656037ull;
        std::uint64_t bytes = 0;
        std::array<char, 65536> chunk;
        while (stream)
        {
            stream.read(chunk.data(), chunk.size());
            const auto size = stream.gcount();
            bytes += size;
            for (std::streamsize i = 0; i < size; ++i)
                hash = (hash ^ static_cast<unsigned char>(chunk[i])) * 1099511628211ull;
        }
        if (!stream.eof() || stream.bad() || bytes != fs::file_size(path, ec) || ec)
            throw std::runtime_error(owner + ": failed reading " + path.u8string());
        files.push_back({{"owner", owner}, {"path", label.empty() ? path.generic_u8string() : label},
                         {"bytes", bytes}, {"hash", Hex(SplitMix64(hash))}});
        return true;
    }

    AssetCatalogEntry Catalog(const std::string& id, const std::string& owner)
    {
        AssetCatalogEntry entry;
        std::string error;
        if (!AssetCatalog::Global().Resolve(id, entry, error))
            throw std::runtime_error(owner + ": " + error);
        // Catalog mounts may resolve entries from catalog.json without a per-asset
        // manifest. Fingerprint the resolved entry as well as files it references.
        catalog[id] = Hex(HashString64(AssetCatalog::SerializeAssetManifest(entry).dump()));
        std::error_code ec;
        if (fs::is_regular_file(entry.manifestPath, ec))
            File(entry.manifestPath, owner, entry.id + "/asset.json");
        return entry;
    }

    void Surface(const MeshGen::ProceduralMaterialDesc& material, const json& spec, const std::string& owner)
    {
        if (const auto& plan = material.surface)
        {
            if (!plan->missing.empty())
                throw std::runtime_error(owner + ": missing material input " + *plan->missing.begin());
            for (const auto& name : plan->recipes)
                File(MeshGen::FindTextureRecipeDirectory() / (name + ".json"), owner, "texturegen/" + name + ".json");
            for (const auto& node : plan->nodes)
                if (!node.external.empty()) File(node.external, owner, node.external.filename().u8string());
            for (const auto* section : {"", "textures", "shared_graph", "surface_graph"})
            {
                const auto& inputs = Field(*section ? Field(spec, section) : spec, "inputs");
                for (const auto& binding : inputs.items())
                    if (plan->required.count(binding.key()) && binding.value().contains("asset"))
                        Catalog(binding.value().at("asset").get<std::string>(), owner + ".inputs." + binding.key());
            }
        }
        for (const auto& variant : material.variants)
            Surface(*variant.second, spec, owner + ".variants." + variant.first);
    }

    // Use the real surface compiler. Its plan accounts for channel shorthand,
    // normal-from-height, input bindings, shared graphs and material variants.
    void Slots(const json& slots, const std::string& owner)
    {
        for (const auto& slot : slots.items())
        {
            const auto where = owner + "." + slot.key();
            if (slot.value().is_string())
            {
                if (!Field(assets, "materials").contains(slot.value().get<std::string>()))
                    throw std::runtime_error(where + ": unknown material " + slot.value().dump());
                continue;
            }
            if (!materials.insert(slot.value().dump()).second) continue;
            MeshGen::ProceduralMaterialDesc desc;
            std::string error;
            if (!MeshGen::ParseProceduralMaterial(slot.key(), slot.value(), desc, error))
                throw std::runtime_error(where + ": " + error);
            Surface(desc, slot.value(), where);
        }
    }

    void Texture(const TextureSourceSpec& spec, const std::string& owner)
    {
        if (spec.kind == TextureSourceKind::File)
            File(fs::u8path(spec.path), owner);
        else if (spec.kind == TextureSourceKind::CatalogAsset)
        {
            const auto entry = Catalog(spec.assetId, owner);
            if (entry.materials.empty()) return;
            const auto& slot = entry.materials.front();
            const auto& path = spec.channel == TextureChannelRole::Normal ? slot.normalTex :
                spec.channel == TextureChannelRole::Orm ? slot.ormTex :
                spec.channel == TextureChannelRole::Height ? slot.heightTex : slot.albedoTex;
            if (!path.empty()) File(entry.ResolveAssetFile(path), owner, entry.id + "/" + path);
        }
    }

    void Terrain(const json& doc, const std::string& owner)
    {
        TerrainComponent component;
        if (doc.contains("height_source")) component.heightSource_ = doc.at("height_source");
        if (doc.contains("splat_source")) component.splatSource_ = doc.at("splat_source");
        if (doc.contains("layers")) component.layers_ = doc.at("layers");
        if (doc.contains("macro_variation")) component.macroVariation_ = doc.at("macro_variation");
        TerrainRecipe terrain;
        std::string error;
        if (!ParseTerrainRecipe(component, Vector3f::ZERO, terrain, error))
            throw std::runtime_error(owner + ": " + error);
        Texture(terrain.heightSource, owner + ".height_source");
        Texture(terrain.splatSource, owner + ".splat_source");
        Texture(terrain.macro.source, owner + ".macro_variation");
        for (size_t i = 0; i < terrain.layers.size(); ++i)
        {
            const auto prefix = owner + ".layers[" + std::to_string(i) + "]";
            const auto& layer = terrain.layers[i];
            Texture(layer.albedoSource, prefix + ".albedo");
            Texture(layer.ormSource, prefix + ".orm");
            Texture(layer.normalSource, prefix + ".normal");
            Texture(layer.heightSource, prefix + ".height");
        }
    }

    void Gltf(const fs::path& file, const std::string& owner)
    try
    {
        if (!File(file, owner)) return;
        std::ifstream input(file, std::ios::binary);
        json doc;
        if (file.extension() == ".glb" || file.extension() == ".GLB")
        {
            // A GLB may also have external buffers or images in its JSON chunk.
            std::array<std::uint32_t, 5> header{};
            if (!input.read(reinterpret_cast<char*>(header.data()), sizeof(header)) ||
                header[0] != 0x46546c67 || header[1] != 2 || header[4] != 0x4e4f534a ||
                header[3] > fs::file_size(file) - sizeof(header))
                throw std::runtime_error(owner + ": invalid GLB header " + file.u8string());
            std::string chunk(header[3], '\0');
            if (!input.read(chunk.data(), header[3]))
                throw std::runtime_error(owner + ": truncated GLB " + file.u8string());
            doc = json::parse(chunk);
        }
        else doc = json::parse(input);
        for (const auto* field : {"buffers", "images"})
            for (const auto& item : Field(doc, field))
            {
                const auto uri = item.value("uri", "");
                if (uri.empty() || uri.rfind("data:", 0) == 0) continue;
                std::string path;
                if (!tinygltf::URIDecode(uri, &path, nullptr) || path.find("://") != std::string::npos)
                    throw std::runtime_error(owner + ": invalid glTF URI " + uri);
                File(file.parent_path() / fs::u8path(path), owner + "." + field);
            }
    }

    catch (const json::exception& e)
    {
        throw std::runtime_error(owner + ": cannot parse " + file.u8string() + ": " + e.what());
    }

    void Model(const json& model, const std::string& owner)
    {
        const auto source = model.value("source", "");
        const auto path = model.value("asset_path", "");
        if (source == "procedural" || source == "primitive")
        {
            const auto asset = model.value("procedural_asset", "");
            if (source == "procedural" && !Field(assets, "meshes").contains(asset))
            {
                const auto file = fs::u8path(asset);
                if (File(file, owner))
                {
                    std::ifstream input(file, std::ios::binary);
                    const auto mesh = json::parse(input, nullptr, false);
                    if (!mesh.is_object())
                        throw std::runtime_error(owner + ": invalid mesh JSON " + asset);
                    Slots(Field(mesh, "materials"), owner + ".materials");
                }
            }
            Slots(Field(model, "procedural_material_overrides"), owner + ".procedural_material_overrides");
            const auto material = model.value("procedural_material", "");
            if (!material.empty() && !Field(assets, "materials").contains(material))
                throw std::runtime_error(owner + ": unknown material " + material);
        }
        else if (source == "gltf_static" || source == "gltf_skinned")
            Gltf(fs::u8path(path), owner);
        else if (source == "catalog_asset")
        {
            const auto entry = Catalog(path, owner);
            if (entry.meshFile.empty()) throw std::runtime_error(owner + ": no mesh in " + path);
            File(entry.ResolveAssetFile(entry.meshFile), owner, entry.id + "/" + entry.meshFile);
            for (const auto& slot : entry.materials)
                for (const auto* tex : {&slot.albedoTex, &slot.normalTex, &slot.ormTex, &slot.emissiveTex})
                    if (!tex->empty()) File(entry.ResolveAssetFile(*tex), owner, entry.id + "/" + *tex);
            if (!entry.collider.file.empty())
                File(entry.ResolveAssetFile(entry.collider.file), owner, entry.id + "/" + entry.collider.file);
        }
    }

    // Discover dependencies from referenced source definitions, never from paths
    // in scene_recipe. Embedded graphs already participate in the section hash.
    void Effect(const json& component, const std::string& owner)
    {
        const auto name = component.at("effect").get<std::string>();
        if (!effects.insert(name).second) return;
        const auto& definitions = Field(assets, "effects");
        if (!definitions.contains(name))
            throw std::runtime_error(owner + ": unknown effect " + name);
        ParticleEffectAsset effect;
        std::string error;
        if (!CompileParticleEffect(definitions.at(name), effect, error))
            throw std::runtime_error(owner + "." + name + ": " + error);
        for (const auto& layer : effect.layers)
        {
            const auto& mask = layer.mask;
            const bool recipe = mask.contains("recipe");
            if (!recipe && !mask.contains("file")) continue;
            const auto where = owner + "." + name + "." + layer.id + ".render.mask";
            const auto file = recipe ? mask.at("recipe").get<std::string>() + ".json" :
                                       mask.at("file").get<std::string>();
            try
            {
                const auto path = ResolveEffectMaskFile(effectDirectory, file);
                File(path, where, "effects/" + file);
                if (recipe)
                {
                    auto [it, inserted] = recipeNodes.try_emplace(path);
                    if (inserted)
                        it->second = json::parse(TextureGraph::Load(path).ToJson()).at("nodes");
                    if (mask.contains("node") && !it->second.contains(mask.at("node").get<std::string>()))
                        throw std::runtime_error("Unknown recipe node " + mask.at("node").dump());
                }
            }
            catch (const std::exception& e)
            {
                throw std::runtime_error(where + " (" + file + "): " + e.what());
            }
        }
    }

    void Node(const json& node)
    {
        const auto path = node.value("path", node.value("name", "root"));
        const auto& components = Field(node, "components");
        if (components.contains("Model")) Model(components.at("Model"), path + ".Model");
        if (components.contains("Terrain")) Terrain(components.at("Terrain"), path + ".Terrain");
        if (components.contains("ParticleEffect")) Effect(components.at("ParticleEffect"), path + ".ParticleEffect");
        if (components.contains("Environment"))
        {
            const auto& env = components.at("Environment");
            if (env.value("mode", "") == "hdri")
            {
                File(fs::u8path(env.value("hdr_path", "")), path + ".Environment.hdr_path");
                const auto diffuse = env.value("diffuse_hdr_path", "");
                if (!diffuse.empty()) File(fs::u8path(diffuse), path + ".Environment.diffuse_hdr_path");
            }
        }
        for (const auto& child : Field(node, "children")) Node(child);
    }
};
} // namespace

bool BuildSceneRecipe(const json& scene, const json& hostFiles, json& result, std::string& error,
                      const fs::path& effectDirectory)
try
{
    error.clear();
    if (!Field(scene, "root").is_object() || !hostFiles.is_array())
        throw std::invalid_argument("Expected a scene root and an array of host files.");
    Inputs inputs(scene, effectDirectory);
    inputs.Slots(Field(inputs.assets, "materials"), "procedural_assets.materials");
    for (const auto& mesh : Field(inputs.assets, "meshes").items())
        inputs.Slots(Field(mesh.value(), "materials"), "procedural_assets.meshes." + mesh.key() + ".materials");
    inputs.Node(scene.at("root"));
    for (size_t i = 0; i < hostFiles.size(); ++i)
    {
        const auto path = fs::u8path(hostFiles.at(i).get<std::string>());
        inputs.File(path, "host[" + std::to_string(i) + "]", path.filename().u8string());
    }
    json sections = json::object();
    const auto hash = SourceHash(scene, sections);
    result = {{"schema_version", 1}, {"generator_version", kGeneratorVersion},
              {"source_hash", hash}, {"sections", std::move(sections)},
              {"files", std::move(inputs.files)}, {"catalog", std::move(inputs.catalog)}};
    return true;
}
catch (const std::exception& e)
{
    error = std::string("Scene recipe: ") + e.what();
    return false;
}

bool VerifySceneRecipe(const json& scene, const json& recipe, const json& hostFiles, std::string& error,
                       const fs::path& effectDirectory)
{
    if (!Field(recipe, "schema_version").is_number_integer() || recipe.at("schema_version") != 1)
        error = "Unsupported scene_recipe.schema_version.";
    else if (!Field(recipe, "generator_version").is_number_integer() ||
             recipe.at("generator_version") != kGeneratorVersion)
        error = "Scene recipe generator_version changed. Review and finalize the scene again.";
    else if (!Field(recipe, "files").is_array() || !Field(recipe, "catalog").is_object())
        error = "Invalid scene_recipe input list.";
    else
    {
        json current;
        if (!BuildSceneRecipe(scene, hostFiles, current, error, effectDirectory)) return false;
        const auto& expected = recipe.at("files");
        const auto& files = current.at("files");
        for (size_t i = 0; i < files.size(); ++i)
        {
            const auto& file = files.at(i);
            if (i < expected.size() && Field(expected.at(i), "bytes").is_number_integer() &&
                expected.at(i) == file) continue;
            const json old = i < expected.size() ? expected.at(i) : json();
            const auto reason = !old.is_object() ? "missing signature" :
                Field(old, "path") != file.at("path") || Field(old, "owner") != file.at("owner") ? "reference changed" :
                Field(old, "bytes") != file.at("bytes") ? "size changed" :
                Field(old, "hash") != file.at("hash") ? "content changed" : "invalid signature";
            error = std::string("Scene recipe input ") + reason + " at files[" + std::to_string(i) + "] " +
                file.at("owner").get<std::string>() + " " + file.at("path").get<std::string>();
            return false;
        }
        if (expected.size() > files.size())
            error = "Scene recipe input no longer referenced at files[" + std::to_string(files.size()) + "].";
        else if (current.at("catalog") != recipe.at("catalog"))
        {
            error = "Scene recipe catalog references changed.";
            for (const auto& entry : current.at("catalog").items())
                if (!recipe.at("catalog").contains(entry.key()) || recipe.at("catalog").at(entry.key()) != entry.value())
                {
                    error = "Scene recipe catalog entry changed: " + entry.key();
                    break;
                }
        }
        else if (current.at("sections") != Field(recipe, "sections"))
        {
            error = "Scene recipe source sections changed.";
            for (const auto& section : current.at("sections").items())
                if (!Field(recipe, "sections").contains(section.key()) ||
                    recipe.at("sections").at(section.key()) != section.value())
                {
                    error = "Scene recipe source changed at " + section.key() + ".";
                    break;
                }
        }
        else if (current != recipe)
            error = "Scene recipe source or metadata changed. Review and finalize the scene again.";
        else return true;
    }
    return false;
}
} // namespace Aurora
