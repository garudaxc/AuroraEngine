#pragma once

#include "tinygltf/json.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace Aurora
{

struct ProceduralMeshAsset
{
    std::string name;
    nlohmann::json meshGraph = nlohmann::json::object();
    nlohmann::json materials = nlohmann::json::object();
    std::uint64_t revision = 1;
};

struct ProceduralMaterialAsset
{
    std::string name;
    nlohmann::json definition = nlohmann::json::object();
    std::uint64_t revision = 1;
};

class ProceduralAssetLibrary
{
public:
    bool DefineMesh(const std::string& name, const nlohmann::json& meshGraph,
        const nlohmann::json& materials, std::string& error);
    bool RemoveMesh(const std::string& name);
    const ProceduralMeshAsset* FindMesh(const std::string& name) const;
    std::vector<const ProceduralMeshAsset*> ListMeshes() const;

    bool DefineMaterial(const std::string& name, const nlohmann::json& definition, std::string& error);
    bool RemoveMaterial(const std::string& name);
    const ProceduralMaterialAsset* FindMaterial(const std::string& name) const;
    std::vector<const ProceduralMaterialAsset*> ListMaterials() const;

    void Clear();
    bool Empty() const { return meshes_.empty() && materials_.empty(); }
    std::uint64_t Revision() const { return revision_; }

    nlohmann::json Serialize() const;
    bool Deserialize(const nlohmann::json& doc, std::string& error);

private:
    std::map<std::string, ProceduralMeshAsset> meshes_;
    std::map<std::string, ProceduralMaterialAsset> materials_;
    std::uint64_t revision_ = 1;
};

} // namespace Aurora
