#include "Scene/ProceduralAssetLibrary.h"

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

bool ProceduralAssetLibrary::DefineMesh(const std::string& name, const json& meshGraph,
    const json& materials, std::string& error)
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

    auto& entry = meshes_[name];
    entry.name = name;
    entry.meshGraph = meshGraph;
    entry.materials = materials.is_null() ? json::object() : materials;
    entry.revision = ++revision_;
    return true;
}

bool ProceduralAssetLibrary::RemoveMesh(const std::string& name)
{
    const auto it = meshes_.find(name);
    if (it == meshes_.end())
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

    auto& entry = materials_[name];
    entry.name = name;
    entry.definition = definition;
    entry.revision = ++revision_;
    return true;
}

bool ProceduralAssetLibrary::RemoveMaterial(const std::string& name)
{
    const auto it = materials_.find(name);
    if (it == materials_.end())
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

void ProceduralAssetLibrary::Clear()
{
    if (meshes_.empty() && materials_.empty())
        return;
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
    return json{
        {"meshes", std::move(meshesJson)},
        {"materials", std::move(matsJson)},
    };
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
            nextMeshes[mit.key()] = ProceduralMeshAsset{mit.key(), graph, mats, ++rev};
        }
    }

    meshes_ = std::move(nextMeshes);
    materials_ = std::move(nextMats);
    revision_ = rev;
    return true;
}

} // namespace Aurora
