#pragma once

#include "Render/MeshGen/MeshGenTypes.h"
#include "Scene/SceneComponent.h"
#include "Scene/Transform.h"
#include <map>
#include <set>

namespace Aurora
{
class ProceduralAssetLibrary;

// Immutable, shared by matching parts. Scene nodes own the lifetime, not the GPU cache.
struct PrefabGeometry
{
    struct Level
    {
        float threshold;
        MeshGen::ProceduralModelData mesh;
    };
    std::uint64_t token = 0;
    std::vector<Level> levels;
    nlohmann::json materials = nlohmann::json::object();
    AABB bounds;
};

struct BoundPrefab;

struct PrefabAssembly
{
    struct Group
    {
        std::string name;
        Transform transform;
        Vector4f tint{1, 1, 1, 1};
        std::shared_ptr<const PrefabGeometry> geometry;
        bool tintable = false;
        std::vector<std::string> parts;
    };
    struct Proxy
    {
        std::string name;
        Transform transform;
        nlohmann::json collider;
    };
    Vector4f lodSphere{0, 0, 0, 0};
    std::vector<Group> groups;
    std::vector<Proxy> proxies;
    nlohmann::json joints = nlohmann::json::object();
    nlohmann::json anchors = nlohmann::json::object();
    nlohmann::json dependencies = nlohmann::json::object();
    std::map<std::string, std::shared_ptr<const BoundPrefab>> scopes;
    std::size_t scopesReused = 0;
    std::size_t groupsReused = 0, meshEvaluations = 0, meshCacheHits = 0;
    nlohmann::json Describe(AgentDetailLevel detail) const;
};

class PrefabInstance final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;
    nlohmann::json Serialize(AgentDetailLevel detail) const override;
    bool Deserialize(const nlohmann::json& data, std::string& error) override;
    bool ApplyPatch(const nlohmann::json&, bool, std::string& error) override;

    // The source of truth. The derived child models and colliders never enter a scene file.
    std::string asset;
    nlohmann::json params = nlohmann::json::object();
    nlohmann::json angles = nlohmann::json::object();
    nlohmann::json instances;
    std::uint64_t seed = 0;
    int forcedLod = -1;
    std::set<std::uint32_t> excluded;
    SceneNode* Extract(std::uint32_t index, const std::string& name, std::string& error);

    bool Compile(ProceduralAssetLibrary& library, PrefabAssembly& out, std::string& error) const;
    bool Rebuild(std::string& error);
    const PrefabAssembly* LastBuild() const { return lastBuild_.get(); }
    std::uint64_t BuildCount() const { return buildCount_; }

private:
    std::shared_ptr<const PrefabAssembly> lastBuild_;
    std::uint64_t buildCount_ = 0;
};
} // namespace Aurora
