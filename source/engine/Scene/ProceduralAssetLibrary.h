#pragma once

#include "tinygltf/json.hpp"
#include "Scene/ParticleEffect.h"
#include "Scene/SurfaceBinding.h"

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace Aurora
{

namespace MeshGen { struct ProceduralMaterialDesc; }

struct ProceduralMeshAsset
{
    std::string name;
    nlohmann::json meshGraph = nlohmann::json::object();
    nlohmann::json materials = nlohmann::json::object();
    std::uint64_t revision = 1;
    uint64_t geometryHash = 0;
    mutable std::map<std::string, std::vector<MaterialInput>> inputs;
};

struct ProceduralMaterialAsset
{
    std::string name;
    nlohmann::json definition = nlohmann::json::object();
    std::uint64_t revision = 1;
    std::shared_ptr<const MeshGen::ProceduralMaterialDesc> parsed;
};

struct PrefabGeometry;
class PrefabMeshCache;
enum class AssetDependencyKind
{
    Prefab,
    Mesh,
    Material
};
using AssetDependency = std::pair<AssetDependencyKind, std::string>;
using AssetDependencies = std::set<AssetDependency>;

class ProceduralAssetLibrary
{
public:
    bool DefineMesh(const std::string& name, const nlohmann::json& meshGraph, const nlohmann::json& materials,
                    std::string& error);
    bool RemoveMesh(const std::string& name);
    const ProceduralMeshAsset* FindMesh(const std::string& name) const;
    std::vector<const ProceduralMeshAsset*> ListMeshes() const;

    bool DefineMaterial(const std::string& name, const nlohmann::json& definition, std::string& error);
    bool RemoveMaterial(const std::string& name);
    const ProceduralMaterialAsset* FindMaterial(const std::string& name) const;
    std::vector<const ProceduralMaterialAsset*> ListMaterials() const;

    bool DefineEffect(const std::string& name, const nlohmann::json& definition, std::string& error);
    const ParticleEffectAsset* FindEffect(const std::string& name) const;
    bool CheckEffect(const std::string& name, const std::string& solo, const std::string& mute,
                     std::string& error) const;

    bool DefinePrefab(const std::string& name, const nlohmann::json& definition, std::string& error);
    // Definitions are linked as a unit, so JSON object key order does not affect references.
    bool DefinePrefabs(const nlohmann::json& definitions, std::string& error);
    std::set<std::string> AffectedPrefabs(const AssetDependency& changed) const;
    AssetDependencies Dependencies(const std::string& prefab) const;
    std::uint64_t PrefabRevision(const std::string& name) const { return prefabRevisions_.at(name); }
    const nlohmann::json* FindPrefab(const std::string& name) const;
    std::shared_ptr<const PrefabGeometry> FindGeometry(const std::string& key) const;
    void CacheGeometry(std::string key, const std::shared_ptr<const PrefabGeometry>& geometry);

    PrefabMeshCache& MeshCache();
    void Clear();
    bool Empty() const { return meshes_.empty() && materials_.empty() && prefabs_.empty() && effects_.empty(); }
    std::uint64_t Revision() const { return revision_; }

    nlohmann::json Serialize() const;
    bool Deserialize(const nlohmann::json& doc, std::string& error);

private:
    friend class Scene; // Preserve revision ordering across staged scene loads.
    void SetDependencies(const std::string& name, AssetDependencies dependencies);
    AssetDependencies DirectDependencies(const nlohmann::json& definition) const;
    std::map<std::string, AssetDependencies> dependencies_;
    std::map<AssetDependency, std::set<std::string>> dependents_;
    std::map<std::string, ProceduralMeshAsset> meshes_;
    std::map<std::string, ProceduralMaterialAsset> materials_;
    std::map<std::string, ParticleEffectAsset> effects_;
    std::map<std::string, nlohmann::json> prefabs_;
    std::map<std::string, std::uint64_t> prefabRevisions_;
    std::shared_ptr<PrefabMeshCache> meshCache_;
    std::map<std::string, std::weak_ptr<const PrefabGeometry>> geometry_;
    std::uint64_t revision_ = 1;
};

} // namespace Aurora
