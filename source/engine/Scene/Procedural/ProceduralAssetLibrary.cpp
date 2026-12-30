#include "Scene/Procedural/ProceduralAssetLibrary.h"
#include "Core/DeterministicRandom.h"
#include <algorithm>
#include "Render/MeshGen/ProceduralMaterial.h"
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace Aurora
{
namespace
{

using nlohmann::json;

bool IsValidAssetName(const std::string& name)
{
    if (name.empty() || name.size() > 128)
        return false;
    return name.find('/') == std::string::npos && name.find('\\') == std::string::npos;
}

} // namespace

bool ProceduralAssetLibrary::DefineMesh(const std::string& name, const json& meshGraph, const json& materials,
                                        std::string& error)
{
    if (!IsValidAssetName(name))
    {
        error = "Invalid procedural mesh asset name: '" + name + "'.";
        return false;
    }
    if (!meshGraph.is_object())
    {
        error = "Procedural mesh '" + name + "' requires a JSON object mesh_graph.";
        return false;
    }
    if (!materials.is_null() && !materials.is_object())
    {
        error = "Procedural mesh '" + name + "' materials must be a JSON object.";
        return false;
    }

    const auto slots = materials.is_null() ? json::object() : materials;
    if (!CheckMeshSlots(slots, *this, error)) return false;
    if (const auto* old = FindMesh(name); old && old->meshGraph == meshGraph && old->materials == slots)
        return true;
    auto& entry = meshes_[name];
    entry.name = name;
    if (entry.meshGraph != meshGraph)
    {
        entry.inputs.clear();
        entry.prepared.clear();
    }
    entry.meshGraph = meshGraph;
    entry.geometryHash = HashString64(meshGraph.dump());
    entry.materials = slots;
    entry.revision = ++revision_;
    const auto it = dependents_.find({AssetDependencyKind::Mesh, name});
    if (it != dependents_.end())
    {
        const auto affected = it->second;
        for (const auto& prefab : affected)
            SetDependencies(prefab, DirectDependencies(prefabs_.at(prefab)));
    }
    return true;
}

bool ProceduralAssetLibrary::RemoveMesh(const std::string& name)
{
    const auto it = meshes_.find(name);
    if (it == meshes_.end() || dependents_.count({AssetDependencyKind::Mesh, name}))
        return false;
    meshes_.erase(it);
    ++revision_;
    return true;
}

const ProceduralMeshAsset* ProceduralAssetLibrary::FindMesh(const std::string& name) const
{
    const auto it = meshes_.find(name);
    return it != meshes_.end() ? &it->second : nullptr;
}

void ProceduralAssetLibrary::FileMesh::Read()
{
    const auto path = std::filesystem::u8path(asset.name);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        throw std::runtime_error("Procedural mesh asset not found: " + asset.name);
    size = std::filesystem::file_size(path);
    modified = std::filesystem::last_write_time(path).time_since_epoch().count();
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open procedural mesh: " + asset.name);
    try
    {
        auto doc = json::parse(input);
        if (doc.contains("materials") && doc["materials"].is_object()) asset.materials = doc["materials"];
        asset.meshGraph = doc.contains("mesh_graph") ? std::move(doc["mesh_graph"]) : std::move(doc);
        asset.geometryHash = HashString64(asset.meshGraph.dump());
    }
    catch (const json::exception& e)
    {
        throw std::runtime_error(asset.name + ": " + e.what());
    }
    if (!Current()) throw std::runtime_error("Procedural mesh changed while reading: " + asset.name);
}

bool ProceduralAssetLibrary::FileMesh::Current() const
{
    const auto path = std::filesystem::u8path(asset.name);
    std::error_code ec;
    return std::filesystem::file_size(path, ec) == size && !ec &&
        std::filesystem::last_write_time(path, ec).time_since_epoch().count() == modified && !ec;
}

const ProceduralMeshAsset* ProceduralAssetLibrary::FindModelMesh(const std::string& nameOrPath) const
{
    if (const auto* named = FindMesh(nameOrPath)) return named;
    const auto it = files_.find(nameOrPath);
    return it != files_.end() && it->second.Current() ? &it->second.asset : nullptr;
}

std::vector<const ProceduralMeshAsset*> ProceduralAssetLibrary::ListMeshes() const
{
    std::vector<const ProceduralMeshAsset*> out;
    out.reserve(meshes_.size());
    for (const auto& [_, asset] : meshes_)
        out.push_back(&asset);
    return out;
}

bool ProceduralAssetLibrary::DefineMaterial(const std::string& name, const json& definition, std::string& error)
{
    if (!IsValidAssetName(name))
    {
        error = "Invalid procedural material asset name: '" + name + "'.";
        return false;
    }
    if (!definition.is_object())
    {
        error = "Procedural material '" + name + "' requires a JSON object definition.";
        return false;
    }

    if (const auto* old = FindMaterial(name); old && old->definition == definition)
        return true;
    auto parsed = std::make_shared<MeshGen::ProceduralMaterialDesc>();
    if (!MeshGen::ParseProceduralMaterial(name, definition, *parsed, error)) return false;
    if (parsed->surface && !parsed->surface->missing.empty())
    {
        error = name + ": unbound material inputs " + json(parsed->surface->missing).dump();
        return false;
    }
    auto& entry = materials_[name];
    entry.parsed = std::move(parsed);
    entry.name = name;
    entry.definition = definition;
    entry.revision = ++revision_;
    return true;
}

bool ProceduralAssetLibrary::RemoveMaterial(const std::string& name)
{
    const auto it = materials_.find(name);
    if (it == materials_.end() || dependents_.count({AssetDependencyKind::Material, name}))
        return false;
    materials_.erase(it);
    ++revision_;
    return true;
}

const ProceduralMaterialAsset* ProceduralAssetLibrary::FindMaterial(const std::string& name) const
{
    const auto it = materials_.find(name);
    return it != materials_.end() ? &it->second : nullptr;
}

std::vector<const ProceduralMaterialAsset*> ProceduralAssetLibrary::ListMaterials() const
{
    std::vector<const ProceduralMaterialAsset*> out;
    out.reserve(materials_.size());
    for (const auto& [_, asset] : materials_)
        out.push_back(&asset);
    return out;
}

bool ProceduralAssetLibrary::DefineEffect(const std::string& name, const json& definition, std::string& error)
{
    if (!IsValidAssetName(name) || (definition.contains("id") && definition.at("id") != name))
    {
        error = "Invalid effect name or mismatched definition.id: " + name;
        return false;
    }
    if (const auto* old = FindEffect(name); old && old->definition == definition)
        return true;
    ParticleEffectAsset compiled;
    if (!CompileParticleEffect(definition, compiled, error))
    {
        error = name + ": " + error;
        return false;
    }
    compiled.revision = ++revision_;
    effects_.insert_or_assign(name, std::move(compiled));
    return true;
}

const ParticleEffectAsset* ProceduralAssetLibrary::FindEffect(const std::string& name) const
{
    const auto it = effects_.find(name);
    return it != effects_.end() ? &it->second : nullptr;
}

bool ProceduralAssetLibrary::CheckEffect(const std::string& name, const std::string& solo,
                                        const std::string& mute, std::string& error) const
{
    const auto* asset = FindEffect(name);
    if (!asset)
    {
        error = "ParticleEffect.effect: unknown effect '" + name + "'. Define it first with define_effect.";
        return false;
    }
    for (const auto* id : {&solo, &mute})
    {
        if (!id->empty() && std::none_of(asset->layers.begin(), asset->layers.end(),
            [id](const EffectLayer& layer) { return layer.id == *id; }))
        {
            error = std::string("ParticleEffect.") + (id == &solo ? "solo" : "mute") +
                ": unknown layer '" + *id + "' in '" + name + "'.";
            return false;
        }
    }
    return true;
}

AssetDependencies ProceduralAssetLibrary::DirectDependencies(const json& definition) const
{
    AssetDependencies result;
    for (const auto& part : definition.at("parts"))
    {
        if (part.contains("prefab"))
        {
            result.emplace(AssetDependencyKind::Prefab, part.at("prefab").get<std::string>());
            continue;
        }
        const auto mesh = part.at("mesh").get<std::string>();
        result.emplace(AssetDependencyKind::Mesh, mesh);
        const auto material = part.value("material", std::string());
        if (!material.empty())
            result.emplace(AssetDependencyKind::Material, material);
        else if (const auto* asset = FindMesh(mesh))
            for (const auto& binding : asset->materials)
                if (binding.is_string())
                    result.emplace(AssetDependencyKind::Material, binding.get<std::string>());
    }
    return result;
}

void ProceduralAssetLibrary::SetDependencies(const std::string& name, AssetDependencies dependencies)
{
    auto& old = dependencies_[name];
    if (old == dependencies)
        return;
    for (const auto& edge : old)
    {
        auto it = dependents_.find(edge);
        it->second.erase(name);
        if (it->second.empty())
            dependents_.erase(it);
    }
    old = std::move(dependencies);
    for (const auto& edge : old)
        dependents_[edge].insert(name);
}

std::set<std::string> ProceduralAssetLibrary::AffectedPrefabs(const AssetDependency& changed) const
{
    std::set<std::string> result;
    std::vector<AssetDependency> pending{changed};
    if (changed.first == AssetDependencyKind::Prefab)
        result.insert(changed.second);
    while (!pending.empty())
    {
        const auto it = dependents_.find(pending.back());
        pending.pop_back();
        if (it != dependents_.end())
            for (const auto& parent : it->second)
                if (result.insert(parent).second)
                    pending.emplace_back(AssetDependencyKind::Prefab, parent);
    }
    return result;
}

AssetDependencies ProceduralAssetLibrary::Dependencies(const std::string& prefab) const
{
    AssetDependencies result;
    std::vector<std::string> pending{prefab};
    while (!pending.empty())
    {
        const auto it = dependencies_.find(pending.back());
        pending.pop_back();
        if (it != dependencies_.end())
            for (const auto& edge : it->second)
                if (result.insert(edge).second && edge.first == AssetDependencyKind::Prefab)
                    pending.push_back(edge.second);
    }
    return result;
}

bool ProceduralAssetLibrary::DefinePrefab(const std::string& name, const json& definition, std::string& error)
{
    return DefinePrefabs(json{{name, definition}}, error);
}

bool ProceduralAssetLibrary::DefinePrefabs(const json& definitions, std::string& error)
{
    if (!definitions.is_object())
    {
        error = "prefabs must be an object.";
        return false;
    }
    // Stage edges before replacing live definitions. A cycle in a disabled branch is invalid too.
    std::map<std::string, AssetDependencies> staged;
    try
    {
        for (auto it = definitions.begin(); it != definitions.end(); ++it)
        {
            const auto& def = it.value();
            const auto& name = it.key();
            if (!IsValidAssetName(name) || !def.is_object() || def.value("schema_version", 0) != 1 ||
                def.value("id", name) != name || !def.contains("parts") || !def.at("parts").is_array() ||
                def.at("parts").empty() || def.at("parts").size() > 4096)
            {
                error = name + ": expected matching id, schema_version 1 and 1..4096 parts.";
                return false;
            }
            if (const auto* previous = FindPrefab(name); previous && *previous == def)
                continue;
            for (const auto& part : def.at("parts"))
                if (!part.is_object() || part.contains("mesh") == part.contains("prefab"))
                {
                    error = name + ": each part requires exactly one mesh or prefab.";
                    return false;
                }
            staged[name] = DirectDependencies(def);
        }
    }
    catch (const json::exception& e)
    {
        error = e.what();
        return false;
    }

    std::map<std::string, size_t> heights;
    std::vector<std::string> path;
    auto visit = [&](auto&& self, const std::string& name) -> size_t
    {
        if (const auto it = heights.find(name); it != heights.end())
            return it->second;
        if (std::find(path.begin(), path.end(), name) != path.end() || path.size() >= 8)
        {
            error = path.size() >= 8 ? "Prefab nesting exceeds 8: " : "Prefab cycle: ";
            for (const auto& entry : path)
                error += entry + " -> ";
            error += name;
            return 0;
        }
        const auto* edges =
            staged.count(name) ? &staged.at(name) : (dependencies_.count(name) ? &dependencies_.at(name) : nullptr);
        if (!edges)
        {
            error = (path.empty() ? name : path.back()) + ": unknown prefab " + name;
            return 0;
        }
        path.push_back(name);
        size_t height = 1;
        for (const auto& [kind, ref] : *edges)
        {
            if (kind == AssetDependencyKind::Prefab)
            {
                const auto child = self(self, ref);
                if (!child)
                    return 0;
                height = (std::max)(height, child + 1);
                if (height > 8)
                {
                    error = name + ": prefab nesting exceeds 8";
                    return 0;
                }
            }
            else if (kind == AssetDependencyKind::Mesh ? !FindMesh(ref) : !FindMaterial(ref))
            {
                error = name + (kind == AssetDependencyKind::Mesh ? ": unknown mesh " : ": unknown material ") + ref;
                return 0;
            }
        }
        path.pop_back();
        return heights[name] = height;
    };
    for (const auto& entry : staged)
        for (const auto& root : AffectedPrefabs({AssetDependencyKind::Prefab, entry.first}))
            if (!visit(visit, root))
                return false;
    for (auto& [name, edges] : staged)
    {
        prefabs_[name] = definitions.at(name);
        SetDependencies(name, std::move(edges));
        prefabRevisions_[name] = ++revision_;
    }
    return true;
}

const json* ProceduralAssetLibrary::FindPrefab(const std::string& name) const
{
    auto it = prefabs_.find(name);
    return it == prefabs_.end() ? nullptr : &it->second;
}

std::shared_ptr<const PrefabGeometry> ProceduralAssetLibrary::FindGeometry(const std::string& key) const
{
    auto it = geometry_.find(key);
    return it == geometry_.end() ? nullptr : it->second.lock();
}

void ProceduralAssetLibrary::CacheGeometry(std::string key, const std::shared_ptr<const PrefabGeometry>& geometry)
{
    if (geometry_.size() >= 256)
    {
        for (auto it = geometry_.begin(); it != geometry_.end();)
            if (it->second.expired())
                it = geometry_.erase(it);
            else
                ++it;
    }
    geometry_[std::move(key)] = geometry;
}

void ProceduralAssetLibrary::Clear()
{
    meshCache_.reset();
    geometry_.clear();
    files_.clear();
    if (Empty())
        return;
    dependencies_.clear();
    dependents_.clear();
    prefabRevisions_.clear();
    prefabs_.clear();
    effects_.clear();
    meshes_.clear();
    materials_.clear();
    ++revision_;
}

json ProceduralAssetLibrary::Serialize() const
{
    json meshesJson = json::object();
    for (const auto& [k, v] : meshes_)
    {
        meshesJson[k] = json{
            {"mesh_graph", v.meshGraph},
            {"materials", v.materials},
        };
    }
    json matsJson = json::object();
    for (const auto& [k, v] : materials_)
        matsJson[k] = v.definition;
    json out{
        {"prefabs", prefabs_},
        {"meshes", std::move(meshesJson)},
        {"materials", std::move(matsJson)},
    };
    for (const auto& [name, asset] : effects_)
        out["effects"][name] = asset.definition;
    return out;
}

bool ProceduralAssetLibrary::Deserialize(const json& doc, std::string& error)
{
    if (doc.is_null())
    {
        Clear();
        return true;
    }
    if (!doc.is_object())
    {
        error = "'procedural_assets' must be a JSON object.";
        return false;
    }
    std::map<std::string, ProceduralMeshAsset> nextMeshes;
    std::map<std::string, ProceduralMaterialAsset> nextMats;
    std::uint64_t rev = revision_;

    if (const auto it = doc.find("materials"); it != doc.end())
    {
        if (!it->is_object())
        {
            error = "'procedural_assets.materials' must be an object.";
            return false;
        }
        for (auto mit = it->begin(); mit != it->end(); ++mit)
        {
            if (!IsValidAssetName(mit.key()) || !mit.value().is_object())
            {
                error = "Invalid procedural material entry: " + mit.key();
                return false;
            }
            nextMats[mit.key()] = ProceduralMaterialAsset{mit.key(), mit.value(), ++rev};
        }
    }
    if (const auto it = doc.find("meshes"); it != doc.end())
    {
        if (!it->is_object())
        {
            error = "'procedural_assets.meshes' must be an object.";
            return false;
        }
        for (auto mit = it->begin(); mit != it->end(); ++mit)
        {
            if (!IsValidAssetName(mit.key()) || !mit.value().is_object())
            {
                error = "Invalid procedural mesh entry: " + mit.key();
                return false;
            }
            const json& obj = mit.value();
            const json graph = obj.contains("mesh_graph") ? obj["mesh_graph"] : obj;
            const json mats = obj.contains("materials") ? obj["materials"] : json::object();
            if (!graph.is_object() || !mats.is_object())
            {
                error = "Invalid mesh_graph or materials for asset: " + mit.key();
                return false;
            }
            nextMeshes[mit.key()] = ProceduralMeshAsset{mit.key(), graph, mats, ++rev, HashString64(graph.dump())};
        }
    }

    ProceduralAssetLibrary parsed;
    parsed.meshes_ = std::move(nextMeshes);
    parsed.revision_ = rev;
    for (auto& item : nextMats)
        if (!parsed.DefineMaterial(item.first, item.second.definition, error)) return false;
    for (auto& item : parsed.meshes_)
        if (!CheckMeshSlots(item.second.materials, parsed, error)) return false;
    if (const auto it = doc.find("prefabs"); it != doc.end() && !parsed.DefinePrefabs(*it, error))
        return false;
    if (const auto it = doc.find("effects"); it != doc.end())
    {
        if (!it->is_object())
        {
            error = "'procedural_assets.effects' must be an object.";
            return false;
        }
        for (auto effect = it->begin(); effect != it->end(); ++effect)
            if (!parsed.DefineEffect(effect.key(), effect.value(), error))
                return false;
    }
    *this = std::move(parsed);
    return true;
}

} // namespace Aurora
