#pragma once

#include "Render/MeshGen/MeshGenTypes.h"
#include "Scene/SceneComponent.h"
#include "Scene/SceneTypes.h"
#include "Scene/Transform.h"
#include "Scene/Procedural/SurfaceBinding.h"
#include "Render/TextureGen/MarkingAtlas.h"
#include <map>
#include <set>

namespace Aurora
{
class ProceduralAssetLibrary;
class ProceduralBuild;

// Immutable, shared by matching parts. Scene nodes own the lifetime, not the GPU cache.
struct PrefabGeometry
{
    struct Level
    {
        float threshold;
        MeshGen::ProceduralModelData mesh;
        std::vector<MaterialInput> inputs;
        // Marking levels can draw the leading quads from level zero.
        uint32_t sharedIndexCount = 0;
    };
    static uint64_t NextToken();
    std::uint64_t token = NextToken();
    std::shared_ptr<const TextureGen::MarkingPage> markingPage;
    Vector4f ink{1,1,1,1};
    std::vector<Level> levels;
    nlohmann::json materials = nlohmann::json::object();
    AABB bounds;
};

struct BoundPrefab;
struct Marking
{
    std::string path, root, text, icon, color;
    Transform local, parent;
    nlohmann::json paths;
    float height = .15f;
    int lastLod = 1;
    unsigned digits = 0;
};
struct PrefabPlacement
{
    uint32_t index = 0, serial = 0;
    std::string id, variant;
    std::map<std::string,std::string> labels;
};
struct MarkingBlock
{
    std::string name;
    Transform local;
    std::shared_ptr<const PrefabGeometry> geometry;
    size_t glyphs = 0;
    Vector4f lodSphere;
    std::string owner;
};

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
        std::string owner;
    };
    struct Proxy
    {
        std::string name;
        Transform transform;
        nlohmann::json collider;
        std::string owner;
        Transform offset;
    };

    // Retained *before* flattening to draw groups. Index zero is the assembly root.
    struct Joint
    {
        std::string path;
        size_t parent;
        Transform rest;
        Vector3f axis;
        float minimum, maximum, initial; // Degrees for hinges, meters for sliders.
        bool slider;
    };
    struct Socket
    {
        size_t joint;
        Transform offset;
    };
    struct Output
    {
        size_t joint;
        NodeId node;
        Transform offset;
        bool proxy;
    };
    std::vector<Joint> rig{{"body", 0, {}, Vector3f::UNIT_Z, 0, 0, 0, false}};
    std::map<std::string, size_t> jointIndices{{"body", 0}};
    std::map<std::string, Socket> sockets;
    std::vector<Output> outputs;
    Transform placement;
    bool single = false;
    Vector4f lodSphere{0, 0, 0, 0};
    std::vector<Group> groups;
    std::vector<Marking> markings;
    std::vector<MarkingBlock> blocks;
    std::vector<PrefabPlacement> placements;
    std::map<std::string,size_t> variants;
    uint64_t sourceId = 0;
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
    nlohmann::json offsets = nlohmann::json::object();
    nlohmann::json instances;
    std::uint64_t seed = 0, sourceId = 0;
    uint32_t serialStart = 0;
    std::string materialVariant;
    int forcedLod = -1;
    std::set<std::uint32_t> excluded;
    SceneNode* Extract(std::uint32_t index, const std::string& name, std::string& error);

    bool Compile(ProceduralAssetLibrary& library, PrefabAssembly& out, std::string& error,
                 ProceduralBuild* build = nullptr) const;
    bool Rebuild(std::string& error, ProceduralBuild* build = nullptr);
    bool PrepareAppearance(PrefabAssembly& plan, const std::vector<struct InstanceRecord>& records,
                           ProceduralAssetLibrary& library, std::string& error);
    std::shared_ptr<const PrefabAssembly> SharedBuild() const { return lastBuild_; }
    const PrefabAssembly* LastBuild() const { return lastBuild_.get(); }
    std::uint64_t BuildCount() const { return buildCount_; }

private:
    std::shared_ptr<const PrefabAssembly> lastBuild_;
    std::uint64_t buildCount_ = 0;
};
} // namespace Aurora
