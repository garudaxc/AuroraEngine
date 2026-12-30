#pragma once

#include "Physics/ColliderLoader.h"
#include "Physics/PhysicsTypes.h"
#include "Render/Terrain/TerrainGenerator.h"
#include "Scene/Scene.h"

#include <Jolt/Jolt.h>
#include <Jolt/Core/JobSystem.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aurora
{

class ColliderComponent;
class ModelComponent;

struct PhysicsWorldConfig
{
    std::uint32_t maxBodies = 16384u;
    std::uint32_t numBodyMutexes = 0u; // 0 = Jolt auto
    std::uint32_t maxBodyPairs = 16384u;
    std::uint32_t maxContactConstraints = 4096u;
    std::uint32_t tempAllocatorBytes = 10u * 1024u * 1024u;
    bool deterministicSingleThread = false;
    std::uint32_t workerThreads = 0u; // 0 = clamp(hw/2, 1, 4)
    bool enableDefaultGroundPlane = true;
    Vector3f gravity{0.0f, 0.0f, -9.81f};
};

// Optional callback supplied by the host renderer (e.g., TerrainRenderer::GetCpuField)
// so PhysicsWorld reuses the exact quantized heightfield already uploaded to GPU.
using TerrainFieldProvider = std::function<std::shared_ptr<const TerrainCpuField>(NodeId)>;

class PhysicsWorld
{
public:
    PhysicsWorld();
    ~PhysicsWorld();

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    bool Initialize(const PhysicsWorldConfig& config = {});
    void Shutdown();
    bool IsInitialized() const { return initialized_; }

    // Synchronizes TerrainComponent, ColliderComponent, CatalogAsset, Primitive & InstanceComponent
    // nodes from the scene into Jolt Physics incrementally.
    bool SyncFromScene(const Scene& scene,
        const TerrainFieldProvider& terrainProvider = {},
        std::string* outError = nullptr);

    // Explicitly registers or updates a terrain heightfield body directly (useful for standalone tests
    // or immediate push after TerrainRenderer completes an async height build).
    bool UpsertTerrainHeightField(NodeId nodeId,
        const std::shared_ptr<const TerrainCpuField>& field,
        std::uint64_t terrainRevision = 0,
        std::string* outError = nullptr);

    void RemoveNodeBodies(NodeId nodeId);
    void ClearAllBodies();

    // Advances simulation by fixedDeltaTime (mainly used if dynamic bodies are present;
    // CharacterVirtual steps independently in M1.4 via ExtendedUpdate).
    void Step(float fixedDeltaTime);

    // ========================================================================
    // Spatial Queries (all inputs & outputs in Aurora Z-up world space)
    // ========================================================================

    bool Raycast(const Vector3f& origin,
        const Vector3f& direction,
        float maxDistance,
        std::uint32_t layerMask,
        PhysicsHit& outHit,
        NodeId ignoreNodeId = InvalidNodeId, bool solidsOnly = false,
        const std::vector<NodeId>* ignored = nullptr) const;

    // Tests a full oriented solid volume, even with zero translation.
    bool OverlapBox(const Vector3f& center, const Quaternionf& rotation, const Vector3f& extents,
        const std::vector<NodeId>& ignored, PhysicsHit& hit) const;
    bool SetKinematicPose(NodeId node, const Transform& world);
    std::uint32_t KinematicBodyId(NodeId node) const;
    std::string SurfaceAt(const Scene& scene, const PhysicsHit& hit) const;

    bool Sweep(const PhysicsSweepShape& shape,
        const Vector3f& from,
        const Vector3f& to,
        std::uint32_t layerMask,
        PhysicsHit& outHit,
        NodeId ignoreNodeId = InvalidNodeId) const;

    bool SweepSphere(const Vector3f& from,
        const Vector3f& to,
        float radius,
        std::uint32_t layerMask,
        PhysicsHit& outHit,
        NodeId ignoreNodeId = InvalidNodeId) const;

    // Multi-point downward raycast placement for assets/props over uneven terrain & rocks.
    bool DropToGround(const Vector3f& xyCenter,
        float startZ,
        float maxDistance,
        float footprintRadiusM,
        float sinkM,
        float maxSlopeDeg,
        Vector3f& outPosition,
        Quaternionf& outAlignedRotation,
        float& outSlopeDeg,
        PhysicsHit* outCenterHit = nullptr,
        NodeId ignoreNodeId = InvalidNodeId) const;

    // Convenience terrain height query via cached TerrainCpuField (fast path) or Raycast fallback.
    bool SampleTerrainHeight(float worldX, float worldY, float& outHeightZ, Vector3f* outNormal = nullptr) const;

    PhysicsWorldStats Stats() const { return stats_; }

    // Direct Jolt accessors for M1.4 CharacterVirtual / CameraCollision
    JPH::PhysicsSystem* NativeSystem() { return physicsSystem_.get(); }
    const JPH::PhysicsSystem* NativeSystem() const { return physicsSystem_.get(); }
    JPH::TempAllocator* TempAllocator() { return tempAllocator_.get(); }
    const AuroraBroadPhaseLayerInterface& BroadPhaseLayers() const { return broadPhaseLayers_; }
    const AuroraObjectVsBroadPhaseLayerFilter& ObjectVsBroadPhaseFilter() const { return objectVsBroadPhaseFilter_; }
    const AuroraObjectLayerPairFilter& ObjectLayerPairFilter() const { return objectLayerPairFilter_; }

    NodeId LookupNodeId(JPH::BodyID bodyId) const;
    PhysicsLayer LookupBodyLayer(JPH::BodyID bodyId) const;

private:
    struct BodyMeta
    {
        NodeId nodeId = InvalidNodeId;
        PhysicsLayer layer = PhysicsLayer::StaticProp;
        std::uint32_t instanceBaseIndex = 0;
    };

    struct TrackedNode
    {
        std::uint64_t signature = 0;
        std::vector<JPH::BodyID> bodyIds;
        bool isKinematic = false;
        bool isTerrain = false;
        std::uint32_t terrainResolution = 0;
        std::uint32_t instanceCount = 0;
        std::shared_ptr<const TerrainCpuField> terrainField;
    };

    void UpdateDefaultGroundPlane(bool shouldExist);
    void DestroyTrackedNode(TrackedNode& tracked);
    void RecomputeStats(double syncMs);

    JPH::ShapeRefC BuildNodeBaseShape(const Scene& scene,
        const SceneNode& node,
        const ModelComponent* model,
        const ColliderComponent* collider,
        std::string& error);

    bool initialized_ = false;
    PhysicsWorldConfig config_{};

    AuroraBroadPhaseLayerInterface broadPhaseLayers_;
    AuroraObjectVsBroadPhaseLayerFilter objectVsBroadPhaseFilter_;
    AuroraObjectLayerPairFilter objectLayerPairFilter_;

    std::unique_ptr<JPH::TempAllocatorImpl> tempAllocator_;
    std::unique_ptr<JPH::JobSystem> jobSystem_;
    std::unique_ptr<JPH::PhysicsSystem> physicsSystem_;

    ColliderShapeCache assetShapeCache_;
    std::unordered_map<NodeId, TrackedNode> trackedNodes_;
    std::unordered_map<std::uint32_t, BodyMeta> bodyMeta_;
    JPH::BodyID defaultGroundBodyId_;

    std::uint64_t lastSyncedSceneRevision_ = 0;
    std::uint64_t lastTerrainProviderCheckHash_ = 0;
    PhysicsWorldStats stats_{};
};

} // namespace Aurora
