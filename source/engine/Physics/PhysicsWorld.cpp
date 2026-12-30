#include "Core/stdheader.h"
#include "Physics/PhysicsWorld.h"
#include "Physics/JoltTypeRegistry.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/MeshGen/MeshGraph.h"
#include "Resource/AssetCatalog.h"
#include "Scene/ColliderComponent.h"
#include "Scene/InstanceComponent.h"
#include "Scene/SceneComponents.h"
#include "Scene/TerrainComponent.h"

#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <thread>
#include <unordered_set>

namespace Aurora
{
namespace
{

constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
constexpr std::size_t kMaxInstancesPerCompoundChunk = 256u;

std::uint64_t HashCombine64(std::uint64_t h, std::uint64_t v)
{
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdULL;
    v ^= v >> 33;
    v *= 0xc4ceb9fe1a85ec53ULL;
    v ^= v >> 33;
    return h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2));
}

std::uint64_t HashFloatBits(float f)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    return static_cast<std::uint64_t>(bits);
}

std::uint64_t HashMatrix(const Matrix4f& m)
{
    std::uint64_t h = 0x517cc1b727220a95ULL;
    for (float v : m.m)
        h = HashCombine64(h, HashFloatBits(v));
    return h;
}

std::uint64_t HashString(std::string_view s)
{
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s)
    {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

class LayerMaskObjectFilter final : public JPH::ObjectLayerFilter
{
public:
    explicit LayerMaskObjectFilter(std::uint32_t mask) : mask_(mask) {}
    bool ShouldCollide(JPH::ObjectLayer inLayer) const override
    {
        if (inLayer >= 32)
            return false;
        return (mask_ & (1u << static_cast<std::uint32_t>(inLayer))) != 0u;
    }

private:
    std::uint32_t mask_;
};

class LayerMaskBroadPhaseFilter final : public JPH::BroadPhaseLayerFilter
{
public:
    explicit LayerMaskBroadPhaseFilter(std::uint32_t mask) : mask_(mask) {}
    bool ShouldCollide(JPH::BroadPhaseLayer inLayer) const override
    {
        if (inLayer == PhysicsBroadPhaseLayers::NonMoving)
            return (mask_ & (kPhysicsMaskTerrain | kPhysicsMaskStatic)) != 0u;
        if (inLayer == PhysicsBroadPhaseLayers::Moving)
            return (mask_ & (kPhysicsMaskKinematic | kPhysicsMaskCharacter | PhysicsLayerBit(PhysicsLayer::CameraQuery))) != 0u;
        return false;
    }

private:
    std::uint32_t mask_;
};

class IgnoreNodeBodyFilter final : public JPH::BodyFilter
{
public:
    IgnoreNodeBodyFilter(const PhysicsWorld& world, NodeId ignoreId, bool solidsOnly = false,
        const std::vector<NodeId>* others = nullptr)
        : world_(world), ignoreId_(ignoreId), solidsOnly_(solidsOnly), others_(others)
    {
    }

    bool ShouldCollide(const JPH::BodyID& inBodyID) const override
    {
        const NodeId node = world_.LookupNodeId(inBodyID);
        if (ignoreId_ != InvalidNodeId && node == ignoreId_)
            return false;
        return !others_ || std::find(others_->begin(), others_->end(), node) == others_->end();
    }

    bool ShouldCollideLocked(const JPH::Body& inBody) const override
    {
        return (!solidsOnly_ || !inBody.IsSensor()) && ShouldCollide(inBody.GetID());
    }

private:
    const PhysicsWorld& world_;
    NodeId ignoreId_;
    bool solidsOnly_;
    const std::vector<NodeId>* others_;
};

JPH::ShapeRefC CreateSweepJoltShape(const PhysicsSweepShape& spec)
{
    switch (spec.type)
    {
    case PhysicsSweepShapeType::Sphere:
    {
        const float r = (std::max)(0.01f, spec.radius);
        JPH::SphereShapeSettings s(r);
        const auto res = s.Create();
        return res.IsValid() ? res.Get() : nullptr;
    }
    case PhysicsSweepShapeType::Capsule:
    {
        const float r = (std::max)(0.01f, spec.radius);
        const float hh = (std::max)(0.001f, spec.halfHeight);
        JPH::CapsuleShapeSettings s(hh, r);
        const auto res = s.Create();
        return res.IsValid() ? res.Get() : nullptr;
    }
    case PhysicsSweepShapeType::Box:
    {
        const float hx = (std::max)(0.01f, std::abs(spec.boxHalfExtents.x));
        const float hy = (std::max)(0.01f, std::abs(spec.boxHalfExtents.y));
        const float hz = (std::max)(0.01f, std::abs(spec.boxHalfExtents.z));
        const float cr = (std::min)(0.02f, (std::min)(hx, (std::min)(hy, hz)) * 0.5f);
        JPH::BoxShapeSettings s(ToJoltScale(Vector3f(hx, hy, hz)), cr);
        const auto res = s.Create();
        return res.IsValid() ? res.Get() : nullptr;
    }
    default:
        return nullptr;
    }
}

Quaternionf BuildRotationAlignUpToNormal(const Vector3f& normal)
{
    Vector3f n = normal;
    const float lenSq = n.LengthSQ();
    if (lenSq <= 1e-8f)
        return Quaternionf::IDENTITY;
    n *= 1.0f / std::sqrt(lenSq);
    const float dot = std::clamp(Vector3f::UNIT_Z.Dot(n), -1.0f, 1.0f);
    if (dot > 0.9999f)
        return Quaternionf::IDENTITY;
    if (dot < -0.9999f)
        return Quaternionf(Vector3f::UNIT_X, Mathf::PI);
    Vector3f axis = Vector3f::UNIT_Z.Cross(n);
    const float axisLen = axis.Length();
    if (axisLen <= 1e-6f)
        return Quaternionf::IDENTITY;
    axis /= axisLen;
    return Quaternionf(axis, std::acos(dot));
}

} // namespace

PhysicsWorld::PhysicsWorld() = default;

PhysicsWorld::~PhysicsWorld()
{
    Shutdown();
}

bool PhysicsWorld::Initialize(const PhysicsWorldConfig& config)
{
    Shutdown();
    EnsureAuroraPhysicsInitialized();

    config_ = config;
    tempAllocator_ = std::make_unique<JPH::TempAllocatorImpl>(
        (std::max)(1024u * 1024u, config_.tempAllocatorBytes));

    if (config_.deterministicSingleThread)
    {
        jobSystem_ = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
    }
    else
    {
        const unsigned hw = std::thread::hardware_concurrency();
        const unsigned threads = config_.workerThreads > 0u
            ? std::clamp(config_.workerThreads, 1u, 8u)
            : std::clamp(hw > 1u ? hw / 2u : 1u, 1u, 4u);
        jobSystem_ = std::make_unique<JPH::JobSystemThreadPool>(
            JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, static_cast<int>(threads));
    }

    physicsSystem_ = std::make_unique<JPH::PhysicsSystem>();
    physicsSystem_->Init(
        config_.maxBodies,
        config_.numBodyMutexes,
        config_.maxBodyPairs,
        config_.maxContactConstraints,
        broadPhaseLayers_,
        objectVsBroadPhaseFilter_,
        objectLayerPairFilter_);
    physicsSystem_->SetGravity(ToJoltVec3(config_.gravity));

    initialized_ = true;
    lastSyncedSceneRevision_ = 0;
    lastTerrainProviderCheckHash_ = 0;
    RecomputeStats(0.0);
    return true;
}

void PhysicsWorld::Shutdown()
{
    if (initialized_ && physicsSystem_)
        ClearAllBodies();
    assetShapeCache_.Clear();
    trackedNodes_.clear();
    bodyMeta_.clear();
    defaultGroundBodyId_ = JPH::BodyID();
    physicsSystem_.reset();
    jobSystem_.reset();
    tempAllocator_.reset();
    initialized_ = false;
    lastSyncedSceneRevision_ = 0;
    lastTerrainProviderCheckHash_ = 0;
    stats_ = {};
}

void PhysicsWorld::DestroyTrackedNode(TrackedNode& tracked)
{
    if (!physicsSystem_ || tracked.bodyIds.empty())
        return;
    JPH::BodyInterface& bi = physicsSystem_->GetBodyInterface();
    for (const JPH::BodyID id : tracked.bodyIds)
    {
        if (!id.IsInvalid())
        {
            bodyMeta_.erase(id.GetIndexAndSequenceNumber());
            if (bi.IsAdded(id))
                bi.RemoveBody(id);
            bi.DestroyBody(id);
        }
    }
    tracked.bodyIds.clear();
    tracked.terrainField.reset();
}

void PhysicsWorld::RemoveNodeBodies(NodeId nodeId)
{
    const auto it = trackedNodes_.find(nodeId);
    if (it == trackedNodes_.end())
        return;
    DestroyTrackedNode(it->second);
    trackedNodes_.erase(it);
    RecomputeStats(stats_.lastSyncMs);
}

void PhysicsWorld::ClearAllBodies()
{
    if (!physicsSystem_)
        return;
    for (auto& [_, tracked] : trackedNodes_)
        DestroyTrackedNode(tracked);
    trackedNodes_.clear();
    UpdateDefaultGroundPlane(false);
    bodyMeta_.clear();
    lastSyncedSceneRevision_ = 0;
    RecomputeStats(0.0);
}

void PhysicsWorld::UpdateDefaultGroundPlane(bool shouldExist)
{
    if (!physicsSystem_)
        return;
    JPH::BodyInterface& bi = physicsSystem_->GetBodyInterface();
    const bool exists = !defaultGroundBodyId_.IsInvalid();
    if (shouldExist == exists)
        return;

    if (!shouldExist)
    {
        bodyMeta_.erase(defaultGroundBodyId_.GetIndexAndSequenceNumber());
        if (bi.IsAdded(defaultGroundBodyId_))
            bi.RemoveBody(defaultGroundBodyId_);
        bi.DestroyBody(defaultGroundBodyId_);
        defaultGroundBodyId_ = JPH::BodyID();
        return;
    }

    // Large static slab whose top surface lies strictly at Aurora z = 0 (Jolt y = 0).
    JPH::BoxShapeSettings slabSettings(JPH::Vec3(2048.0f, 1.0f, 2048.0f), 0.0f);
    const auto res = slabSettings.Create();
    if (!res.IsValid())
        return;
    JPH::BodyCreationSettings bcs(res.Get(), JPH::RVec3(0.0f, -1.0f, 0.0f), JPH::Quat::sIdentity(),
        JPH::EMotionType::Static, ToJoltLayer(PhysicsLayer::Terrain));
    defaultGroundBodyId_ = bi.CreateAndAddBody(bcs, JPH::EActivation::DontActivate);
    if (!defaultGroundBodyId_.IsInvalid())
        bodyMeta_[defaultGroundBodyId_.GetIndexAndSequenceNumber()] = {InvalidNodeId, PhysicsLayer::Terrain, 0u};
}

bool PhysicsWorld::UpsertTerrainHeightField(NodeId nodeId,
    const std::shared_ptr<const TerrainCpuField>& field,
    std::uint64_t terrainRevision,
    std::string* outError)
{
    if (outError)
        outError->clear();
    if (!initialized_ || !physicsSystem_)
    {
        if (outError)
            *outError = "PhysicsWorld is not initialized.";
        return false;
    }
    if (!field || !field->IsValid() || field->resolution < 4u)
    {
        if (outError)
            *outError = "Invalid TerrainCpuField for HeightFieldShape.";
        return false;
    }

    const uint32 N = field->resolution;
    const Vector2f minXY = field->WorldMinXY();
    const Vector2f maxXY = field->WorldMaxXY();
    const float dx = field->CellSizeX();
    const float dy = field->CellSizeY();

    // Reverse Z rows so Jolt z = -maxY + iz * dy == -(minY + (N - 1 - iz) * dy) == -auroraY exactly.
    JPH::HeightFieldShapeSettings hfSettings;
    hfSettings.mSampleCount = N;
    hfSettings.mOffset = JPH::Vec3(minXY.x, 0.0f, -maxXY.y);
    hfSettings.mScale = JPH::Vec3(dx, 1.0f, dy);
    hfSettings.mHeightSamples.resize(static_cast<size_t>(N) * N);
    for (uint32 iz = 0; iz < N; ++iz)
    {
        const uint32 srcRow = (N - 1u) - iz;
        const float* src = field->heightMeters.data() + static_cast<size_t>(srcRow) * N;
        float* dst = hfSettings.mHeightSamples.data() + static_cast<size_t>(iz) * N;
        std::memcpy(dst, src, static_cast<size_t>(N) * sizeof(float));
    }

    hfSettings.mBlockSize = (N >= 1024u) ? 4u : 2u;
    hfSettings.mBitsPerSample = 8u;

    const auto shapeRes = hfSettings.Create();
    if (!shapeRes.IsValid())
    {
        if (outError)
            *outError = std::string("Jolt HeightFieldShape creation failed: ") + shapeRes.GetError().c_str();
        return false;
    }

    // Jolt's 8-bit block compression alone can lose centimetres on steep terrain.
    // Share the original R16-decoded vertices with the shape, including any
    // outstanding contacts that outlive removal of this particular body.
    auto* heightShape = static_cast<JPH::HeightFieldShape*>(shapeRes.Get().GetPtr());
    if (heightShape->GetSampleCount() == N)
    {
        const float* firstRow = field->heightMeters.data() + static_cast<size_t>(N - 1u) * N;
        heightShape->BindExactHeights(std::shared_ptr<const float>(field, firstRow), -static_cast<intptr_t>(N));
    }

    auto& tracked = trackedNodes_[nodeId];
    DestroyTrackedNode(tracked);

    JPH::BodyInterface& bi = physicsSystem_->GetBodyInterface();
    JPH::BodyCreationSettings bcs(shapeRes.Get(), JPH::RVec3::sZero(), JPH::Quat::sIdentity(),
        JPH::EMotionType::Static, ToJoltLayer(PhysicsLayer::Terrain));
    const JPH::BodyID bodyId = bi.CreateAndAddBody(bcs, JPH::EActivation::DontActivate);
    if (bodyId.IsInvalid())
    {
        if (outError)
            *outError = "Jolt failed to allocate terrain static body.";
        return false;
    }

    tracked.isTerrain = true;
    tracked.terrainResolution = N;
    tracked.terrainField = field;
    tracked.signature = terrainRevision;
    tracked.bodyIds.push_back(bodyId);
    bodyMeta_[bodyId.GetIndexAndSequenceNumber()] = {nodeId, PhysicsLayer::Terrain, 0u};

    UpdateDefaultGroundPlane(false);
    physicsSystem_->OptimizeBroadPhase();
    RecomputeStats(stats_.lastSyncMs);
    return true;
}

JPH::ShapeRefC PhysicsWorld::BuildNodeBaseShape(const Scene& scene,
    const SceneNode& node,
    const ModelComponent* model,
    const ColliderComponent* collider,
    std::string& error)
{
    error.clear();
    const ColliderMode mode = collider ? collider->mode_ : ColliderMode::Auto;
    if (mode == ColliderMode::None)
        return nullptr;

    JPH::ShapeRefC shape;
    if (mode == ColliderMode::Box)
    {
        const Vector3f he = collider ? collider->boxHalfExtents_ : Vector3f(0.5f, 0.5f, 0.5f);
        shape = BuildPrimitiveColliderShape(PrimitiveKind::Box, he * 2.0f);
    }
    else if (mode == ColliderMode::Sphere)
    {
        const float r = collider ? collider->sphereRadius_ : 0.5f;
        shape = BuildPrimitiveColliderShape(PrimitiveKind::Sphere, Vector3f(r * 2.0f, r * 2.0f, r * 2.0f));
    }
    else if (mode == ColliderMode::Capsule)
    {
        const float r = (std::max)(0.01f, collider ? collider->capsuleRadius_ : 0.35f);
        const float h = (std::max)(r * 2.0f + 0.002f, collider ? collider->capsuleHeight_ : 1.8f);
        JPH::CapsuleShapeSettings cap(h * 0.5f - r, r);
        const auto res = cap.Create();
        if (res.IsValid())
            shape = res.Get();
    }
    else if (model)
    {
        if (model->source_ == ModelSource::CatalogAsset && !model->assetPath_.empty())
        {
            AssetCatalogEntry resolvedEntry;
            std::string resolveErr;
            if (AssetCatalog::Global().Resolve(model->assetPath_, resolvedEntry, resolveErr))
            {
                if (!collider && resolvedEntry.scaleClass == "micro_scatter")
                    return nullptr;
                shape = assetShapeCache_.GetOrLoadAssetShape(resolvedEntry, error);
            }
            else
            {
                shape = BuildBoxShapeFromAabb(model->LocalBounds());
            }
        }
        else if (model->source_ == ModelSource::Primitive)
        {
            shape = BuildPrimitiveColliderShape(model->primitiveKind_, model->primitiveSize_);
        }
        else if (model->source_ == ModelSource::Procedural && collider)
        {
            if ((mode == ColliderMode::Mesh || mode == ColliderMode::ConvexHull) && !model->proceduralAsset_.empty())
            {
                if (const auto* procAsset = scene.ProceduralAssets().FindModelMesh(model->proceduralAsset_))
                {
                    MeshGen::MeshGraph graph;
                    MeshGen::ProceduralModelData generated;
                    const auto* prepared = procAsset->PreparedModel(model->proceduralParams_);
                    std::string meshErr;
                    if (!prepared && MeshGen::MeshGraph::FromJson(procAsset->meshGraph, graph, meshErr) &&
                        graph.Evaluate(generated, meshErr, model->proceduralParams_))
                        prepared = &generated;
                    if (prepared && !prepared->vertices.empty())
                    {
                        const auto& procModel = *prepared;
                        std::vector<Vector3f> positions;
                        positions.reserve(procModel.vertices.size());
                        for (const auto& v : procModel.vertices)
                            positions.emplace_back(v.position[0], v.position[1], v.position[2]);
                        if (mode == ColliderMode::Mesh && procModel.indices.size() >= 3u)
                            shape = BuildTriangleMeshColliderShape(positions, procModel.indices);
                        else
                            shape = BuildConvexHullColliderShape(positions);
                    }
                }
            }
            if (!shape)
                shape = BuildBoxShapeFromAabb(model->LocalBounds());
        }
        else if (collider)
        {
            shape = BuildBoxShapeFromAabb(model->LocalBounds());
        }
    }
    else if (collider)
    {
        shape = BuildBoxShapeFromAabb(node.LocalBounds());
    }

    if (shape && collider)
        shape = WrapWithLocalOffset(shape, collider->localOffset_);
    return shape;
}

bool PhysicsWorld::SyncFromScene(const Scene& scene,
    const TerrainFieldProvider& terrainProvider,
    std::string* outError)
{
    GA_PROFILE_SCOPE_CAT("PhysicsWorld::SyncFromScene", ProfileCategory::Update);
    if (outError)
        outError->clear();
    if (!initialized_ || !physicsSystem_)
    {
        if (outError)
            *outError = "PhysicsWorld is not initialized.";
        return false;
    }

    const auto startTime = std::chrono::steady_clock::now();

    std::unordered_set<NodeId> aliveNodes;
    bool anyTerrainActive = false;
    bool anyBodyMutated = false;
    bool syncSucceeded = true;

    const auto* envComp = scene.FindFirstComponent<EnvironmentComponent>(true);
    const bool wantDefaultGroundIfNoTerrain = config_.enableDefaultGroundPlane &&
        (!envComp || envComp->infiniteGroundEnabled_);

    JPH::BodyInterface& bi = physicsSystem_->GetBodyInterface();

    scene.VisitPreOrder([&](const SceneNode& node) {
        if (!node.IsActiveInHierarchy())
            return;

        // 1. TerrainComponent -> Jolt HeightFieldShape
        if (const auto* terrain = node.GetComponent<TerrainComponent>())
        {
            if (terrain->IsEnabled() && terrain->collisionEnabled_)
            {
                anyTerrainActive = true;
                aliveNodes.insert(node.Id());

                std::shared_ptr<const TerrainCpuField> field;
                if (terrainProvider)
                    field = terrainProvider(node.Id());

                const Vector3f worldPos = node.WorldPosition();
                if (field && (field->worldOriginXY.x != worldPos.x || field->worldOriginXY.y != worldPos.y ||
                              field->worldOriginZ != worldPos.z))
                    field.reset();
                std::uint64_t sig = 0x1001ULL;
                sig = HashCombine64(sig, terrain->terrainRevision_);
                sig = HashCombine64(sig, HashFloatBits(worldPos.x));
                sig = HashCombine64(sig, HashFloatBits(worldPos.y));
                sig = HashCombine64(sig, HashFloatBits(worldPos.z));
                sig = HashCombine64(sig, field ? reinterpret_cast<std::uintptr_t>(field.get()) : 0u);

                const auto it = trackedNodes_.find(node.Id());
                if (it == trackedNodes_.end() || !it->second.isTerrain || it->second.signature != sig)
                {
                    std::string hfErr;
                    if (!field || !field->IsValid())
                    {
                        // A query may arrive before the renderer has published this revision.
                        // Resolve the same external source rather than inventing a flat base.
                        TerrainRecipe recipe;
                        auto generated = std::make_shared<TerrainCpuField>();
                        if (ParseTerrainRecipe(*terrain, worldPos, recipe, hfErr))
                        {
                            if (recipe.HasLandforms())
                                field = BuildSharedTerrainField(recipe, nullptr, hfErr);
                            else if (GenerateTerrainHeightFieldFromSource(recipe, *generated, nullptr, hfErr))
                                field = std::move(generated);
                        }
                    }
                    if (field && field->IsValid() && UpsertTerrainHeightField(node.Id(), field, sig, &hfErr))
                        anyBodyMutated = true;
                    else
                    {
                        // Remove the old revision in the normal stale-body sweep below.
                        aliveNodes.erase(node.Id());
                        syncSucceeded = false;
                        if (outError && outError->empty())
                            *outError = hfErr;
                    }
                }
                return;
            }
        }

        // 2. Static Props (ColliderComponent, CatalogAsset, Primitive, InstanceComponent)
        const auto* collider = node.GetComponent<ColliderComponent>();
        const auto* model = node.GetComponent<ModelComponent>();
        if (collider && (!collider->IsEnabled() || collider->mode_ == ColliderMode::None))
            return;

        bool shouldCollide = false;
        if (collider)
        {
            shouldCollide = true;
        }
        else if (model && model->IsEnabled() && model->visible_)
        {
            if (model->source_ == ModelSource::CatalogAsset && !model->assetPath_.empty())
            {
                AssetCatalogEntry resolvedEntry;
                std::string resolveErr;
                const bool found = AssetCatalog::Global().Resolve(model->assetPath_, resolvedEntry, resolveErr);
                shouldCollide = !found || resolvedEntry.scaleClass != "micro_scatter";
            }
            else if (model->source_ == ModelSource::Primitive)
            {
                shouldCollide = true;
            }
        }
        if (!shouldCollide)
            return;

        const auto* inst = node.GetComponent<InstanceComponent>();
        const bool moving = collider && collider->motion_ == ColliderMotion::Kinematic;
        const bool useInstances = inst && inst->IsEnabled() && (!collider || collider->includeInstances_);
        if (moving && (useInstances || collider->mode_ != ColliderMode::Box))
        {
            if (outError && outError->empty())
                *outError = node.Path() + ": kinematic colliders require a single box";
            syncSucceeded = false;
            return;
        }
        if (useInstances && inst->InstanceCount() == 0)
            return;

        const Matrix4f worldMat = node.WorldMatrix();
        std::uint64_t sig = 0x2002ULL;
        if (moving)
        {
            const auto scale = node.WorldScale();
            // Exclude rigid motion (including scale decomposition round-off).
            sig = HashCombine64(sig, 0x4b494eULL);
            for (float s : {scale.x, scale.y, scale.z})
                sig = HashCombine64(sig, HashFloatBits(std::round(s * 10000.f) * .0001f));
        }
        else
            sig = HashCombine64(sig, HashMatrix(worldMat));
        if (collider)
        {
            sig = HashCombine64(sig, collider->colliderRevision_);
            sig = HashCombine64(sig, static_cast<std::uint64_t>(collider->mode_));
            sig = HashCombine64(sig, collider->includeInstances_ ? 1u : 0u);
            sig = HashCombine64(sig, collider->isTrigger_ ? 2u : 0u);
        }
        if (model)
        {
            sig = HashCombine64(sig, static_cast<std::uint64_t>(model->source_));
            sig = HashCombine64(sig, static_cast<std::uint64_t>(model->primitiveKind_));
            sig = HashCombine64(sig, HashFloatBits(model->primitiveSize_.x));
            sig = HashCombine64(sig, HashFloatBits(model->primitiveSize_.y));
            sig = HashCombine64(sig, HashFloatBits(model->primitiveSize_.z));
            sig = HashCombine64(sig, HashString(model->assetPath_));
            sig = HashCombine64(sig, HashString(model->proceduralAsset_));
            if (model->source_ == ModelSource::Procedural && !model->proceduralAsset_.empty())
            {
                if (const auto* pa = scene.ProceduralAssets().FindMesh(model->proceduralAsset_))
                {
                    sig = HashCombine64(sig, pa->revision);
                    if (collider && (collider->mode_ == ColliderMode::Mesh || collider->mode_ == ColliderMode::ConvexHull))
                    {
                        // Restored nodes can reuse IDs and revisions. Match the inputs to graph.Evaluate
                        // using the precomputed graph hash and the parameters without serializing them.
                        sig = HashCombine64(sig, pa->geometryHash);
                        sig = HashCombine64(sig, std::hash<nlohmann::json>{}(model->proceduralParams_));
                    }
                }
            }
        }
        if (useInstances)
            sig = HashCombine64(sig, inst->GenerationToken());

        aliveNodes.insert(node.Id());
        const auto existingIt = trackedNodes_.find(node.Id());
        if (existingIt != trackedNodes_.end() && !existingIt->second.isTerrain && existingIt->second.signature == sig)
        {
            if (moving && !SetKinematicPose(node.Id(), node.WorldTransform()))
                syncSucceeded = false;
            return;
        }

        std::string shapeErr;
        JPH::ShapeRefC baseShape = BuildNodeBaseShape(scene, node, model, collider, shapeErr);
        if (!baseShape)
        {
            if (existingIt != trackedNodes_.end())
            {
                DestroyTrackedNode(existingIt->second);
                trackedNodes_.erase(existingIt);
                anyBodyMutated = true;
            }
            return;
        }

        auto& tracked = trackedNodes_[node.Id()];
        DestroyTrackedNode(tracked);
        tracked.isKinematic = moving;
        tracked.isTerrain = false;
        tracked.signature = sig;
        tracked.instanceCount = 0;

        const Transform nodeWorldTf = Transform::FromMatrix(worldMat);
        const bool isSensor = collider && collider->isTrigger_;

        if (useInstances)
        {
            const auto& instances = inst->Instances();
            tracked.instanceCount = static_cast<std::uint32_t>(instances.size());

            // Batch instances into chunked StaticCompoundShapes reusing shared baseShape.
            for (std::size_t chunkStart = 0; chunkStart < instances.size(); chunkStart += kMaxInstancesPerCompoundChunk)
            {
                const std::size_t chunkEnd = (std::min)(instances.size(), chunkStart + kMaxInstancesPerCompoundChunk);
                JPH::StaticCompoundShapeSettings compoundSettings;
                for (std::size_t i = chunkStart; i < chunkEnd; ++i)
                {
                    const auto& item = instances[i];
                    Transform localTf;
                    localTf.SetTranslation(item.position);
                    localTf.SetRotation(item.rotation);
                    localTf.SetScale(item.scale);
                    const Matrix4f instWorldMat = localTf.GetMatrix() * worldMat;
                    const Transform instWorldTf = Transform::FromMatrix(instWorldMat);

                    JPH::ShapeRefC subShape = WrapWithSafeScale(baseShape, instWorldTf.GetScale());
                    if (!subShape)
                        continue;
                    compoundSettings.AddShape(
                        ToJoltVec3(instWorldTf.GetTranslation()),
                        ToJoltQuat(instWorldTf.GetRotation()),
                        subShape.GetPtr(),
                        static_cast<JPH::uint32>(i));
                }

                if (compoundSettings.mSubShapes.empty())
                    continue;
                const auto compRes = compoundSettings.Create();
                if (!compRes.IsValid())
                    continue;

                JPH::BodyCreationSettings bcs(compRes.Get(), JPH::RVec3::sZero(), JPH::Quat::sIdentity(),
                    JPH::EMotionType::Static, ToJoltLayer(PhysicsLayer::StaticProp));
                bcs.mIsSensor = isSensor;
                const JPH::BodyID bodyId = bi.CreateAndAddBody(bcs, JPH::EActivation::DontActivate);
                if (!bodyId.IsInvalid())
                {
                    tracked.bodyIds.push_back(bodyId);
                    bodyMeta_[bodyId.GetIndexAndSequenceNumber()] = {
                        node.Id(), PhysicsLayer::StaticProp, static_cast<std::uint32_t>(chunkStart)};
                }
            }
        }
        else
        {
            JPH::ShapeRefC scaledShape = WrapWithSafeScale(baseShape, nodeWorldTf.GetScale());
            if (scaledShape)
            {
                JPH::BodyCreationSettings bcs(scaledShape.GetPtr(),
                    ToJoltRVec3(nodeWorldTf.GetTranslation()),
                    ToJoltQuat(nodeWorldTf.GetRotation()),
                    moving ? JPH::EMotionType::Kinematic : JPH::EMotionType::Static,
                    ToJoltLayer(moving ? PhysicsLayer::Kinematic : PhysicsLayer::StaticProp));
                bcs.mIsSensor = isSensor;
                const JPH::BodyID bodyId = bi.CreateAndAddBody(bcs, JPH::EActivation::DontActivate);
                if (!bodyId.IsInvalid())
                {
                    tracked.bodyIds.push_back(bodyId);
                    bodyMeta_[bodyId.GetIndexAndSequenceNumber()] = {node.Id(), moving ? PhysicsLayer::Kinematic : PhysicsLayer::StaticProp, 0u};
                }
            }
        }
        if (moving && tracked.bodyIds.empty())
        {
            syncSucceeded = false;
            if (outError && outError->empty())
                *outError = node.Path() + ": kinematic body creation failed";
            aliveNodes.erase(node.Id());
        }
        anyBodyMutated = true;
    });

    // Remove bodies for deleted/disabled nodes
    for (auto it = trackedNodes_.begin(); it != trackedNodes_.end(); )
    {
        if (aliveNodes.find(it->first) == aliveNodes.end())
        {
            DestroyTrackedNode(it->second);
            it = trackedNodes_.erase(it);
            anyBodyMutated = true;
        }
        else
        {
            ++it;
        }
    }

    const bool needGround = !anyTerrainActive && wantDefaultGroundIfNoTerrain;
    const bool hadGround = !defaultGroundBodyId_.IsInvalid();
    UpdateDefaultGroundPlane(needGround);
    if (needGround != hadGround)
        anyBodyMutated = true;

    if (anyBodyMutated)
        physicsSystem_->OptimizeBroadPhase();

    lastSyncedSceneRevision_ = scene.Revision();
    const double elapsedMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - startTime).count();
    RecomputeStats(elapsedMs);
    return syncSucceeded;
}

void PhysicsWorld::Step(float fixedDeltaTime)
{
    if (!initialized_ || !physicsSystem_ || fixedDeltaTime <= 0.0f)
        return;
    physicsSystem_->Update(fixedDeltaTime, 1, tempAllocator_.get(), jobSystem_.get());
}

void PhysicsWorld::RecomputeStats(double syncMs)
{
    stats_ = {};
    stats_.initialized = initialized_;
    stats_.deterministicSingleThread = config_.deterministicSingleThread;
    stats_.hasDefaultGroundPlane = !defaultGroundBodyId_.IsInvalid();
    stats_.sharedAssetShapeCount = static_cast<std::uint32_t>(assetShapeCache_.Size());
    stats_.lastSyncMs = syncMs;

    for (const auto& [_, tracked] : trackedNodes_)
    {
        if (tracked.isTerrain)
        {
            ++stats_.terrainBodyCount;
            stats_.terrainSampleResolution = (std::max)(stats_.terrainSampleResolution, tracked.terrainResolution);
        }
        else
        {
            if (tracked.isKinematic)
                stats_.kinematicBodyCount += static_cast<std::uint32_t>(tracked.bodyIds.size());
            else
                stats_.staticBodyCount += static_cast<std::uint32_t>(tracked.bodyIds.size());
            stats_.instanceColliderCount += tracked.instanceCount;
        }
    }
    stats_.totalBodyCount = physicsSystem_ ? static_cast<std::uint32_t>(physicsSystem_->GetNumBodies()) : 0u;
}

NodeId PhysicsWorld::LookupNodeId(JPH::BodyID bodyId) const
{
    const auto it = bodyMeta_.find(bodyId.GetIndexAndSequenceNumber());
    return it != bodyMeta_.end() ? it->second.nodeId : InvalidNodeId;
}

PhysicsLayer PhysicsWorld::LookupBodyLayer(JPH::BodyID bodyId) const
{
    const auto it = bodyMeta_.find(bodyId.GetIndexAndSequenceNumber());
    return it != bodyMeta_.end() ? it->second.layer : PhysicsLayer::StaticProp;
}

bool PhysicsWorld::SetKinematicPose(NodeId node, const Transform& world)
{
    const auto it = trackedNodes_.find(node);
    if (!initialized_ || it == trackedNodes_.end() || !it->second.isKinematic || it->second.bodyIds.empty())
        return false;
    physicsSystem_->GetBodyInterface().SetPositionAndRotationWhenChanged(it->second.bodyIds.front(),
        ToJoltRVec3(world.GetTranslation()), ToJoltQuat(world.GetRotation()), JPH::EActivation::DontActivate);
    return true;
}

std::uint32_t PhysicsWorld::KinematicBodyId(NodeId node) const
{
    const auto it = trackedNodes_.find(node);
    if (it == trackedNodes_.end() || !it->second.isKinematic || it->second.bodyIds.empty())
        return JPH::BodyID::cInvalidBodyID;
    return it->second.bodyIds.front().GetIndexAndSequenceNumber();
}

std::string PhysicsWorld::SurfaceAt(const Scene& scene, const PhysicsHit& hit) const
{
    if (const auto* node = scene.FindById(hit.nodeId))
        if (const auto* collider = node->GetComponent<ColliderComponent>(); collider && !collider->surfaceId_.empty())
            return collider->surfaceId_;
    if (hit.layer == PhysicsLayer::Terrain)
    {
        const auto it = trackedNodes_.find(hit.nodeId);
        if (it != trackedNodes_.end() && it->second.terrainField)
            return "terrain_" + std::to_string(it->second.terrainField->SampleAll(hit.point.x, hit.point.y).dominantLayer);
    }
    return "default";
}

bool PhysicsWorld::OverlapBox(const Vector3f& center, const Quaternionf& rotation, const Vector3f& extents,
    const std::vector<NodeId>& ignored, PhysicsHit& hit) const
{
    hit = {};
    if (!initialized_ || !(extents.x > 0 && extents.y > 0 && extents.z > 0))
        return false;
    JPH::BoxShape box(ToJoltScale(extents), 0.0f);
    box.SetEmbedded();
    JPH::CollideShapeSettings settings;
    settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> collector;
    physicsSystem_->GetNarrowPhaseQuery().CollideShape(&box, JPH::Vec3::sReplicate(1.0f),
        JPH::RMat44::sRotationTranslation(ToJoltQuat(rotation), ToJoltRVec3(center)), settings, JPH::RVec3::sZero(),
        collector, LayerMaskBroadPhaseFilter(kPhysicsMaskWorld), LayerMaskObjectFilter(kPhysicsMaskWorld),
        IgnoreNodeBodyFilter(*this, InvalidNodeId, true, &ignored));
    if (!collector.HadHit())
        return false;
    hit.hit = true;
    hit.nodeId = LookupNodeId(collector.mHit.mBodyID2);
    hit.layer = LookupBodyLayer(collector.mHit.mBodyID2);
    hit.distance = collector.mHit.mPenetrationDepth;
    hit.point = FromJoltVec3(collector.mHit.mContactPointOn2);
    return true;
}

bool PhysicsWorld::Raycast(const Vector3f& origin,
    const Vector3f& direction,
    float maxDistance,
    std::uint32_t layerMask,
    PhysicsHit& outHit,
    NodeId ignoreNodeId, bool solidsOnly, const std::vector<NodeId>* ignored) const
{
    outHit = {};
    if (!initialized_ || !physicsSystem_ || maxDistance <= 1e-5f || layerMask == 0u)
        return false;

    const float dirLenSq = direction.LengthSQ();
    if (dirLenSq <= 1e-10f || !std::isfinite(dirLenSq))
        return false;
    const Vector3f unitDir = direction * (1.0f / std::sqrt(dirLenSq));
    const Vector3f rayVec = unitDir * maxDistance;

    const JPH::RRayCast ray(ToJoltRVec3(origin), ToJoltVec3(rayVec));
    JPH::RayCastSettings settings;
    settings.mBackFaceModeTriangles = JPH::EBackFaceMode::IgnoreBackFaces;
    settings.mBackFaceModeConvex = JPH::EBackFaceMode::IgnoreBackFaces;
    settings.mTreatConvexAsSolid = true;

    JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector;
    const LayerMaskBroadPhaseFilter bpFilter(layerMask);
    const LayerMaskObjectFilter objFilter(layerMask);
    const IgnoreNodeBodyFilter bodyFilter(*this, ignoreNodeId, solidsOnly, ignored);

    physicsSystem_->GetNarrowPhaseQuery().CastRay(ray, settings, collector, bpFilter, objFilter, bodyFilter);
    if (!collector.HadHit())
        return false;

    const JPH::RayCastResult& res = collector.mHit;
    const JPH::RVec3 hitPosJolt = ray.GetPointOnRay(res.mFraction);

    JPH::Vec3 normalJolt = JPH::Vec3::sAxisY();
    {
        JPH::BodyLockRead lock(physicsSystem_->GetBodyLockInterface(), res.mBodyID);
        if (lock.Succeeded())
        {
            const JPH::Body& body = lock.GetBody();
            normalJolt = body.GetWorldSpaceSurfaceNormal(res.mSubShapeID2, hitPosJolt);
        }
    }

    outHit.hit = true;
    outHit.fraction = res.mFraction;
    outHit.distance = res.mFraction * maxDistance;
    outHit.point = FromJoltVec3(JPH::Vec3(hitPosJolt));
    outHit.normal = FromJoltVec3(normalJolt);
    if (outHit.normal.LengthSQ() > 1e-8f)
        outHit.normal.Normalize();
    else
        outHit.normal = Vector3f::UNIT_Z;
    outHit.slopeDeg = std::acos(std::clamp(outHit.normal.z, -1.0f, 1.0f)) * kRadToDeg;

    if (const auto it = bodyMeta_.find(res.mBodyID.GetIndexAndSequenceNumber()); it != bodyMeta_.end())
    {
        outHit.nodeId = it->second.nodeId;
        outHit.layer = it->second.layer;
        outHit.instanceIndex = it->second.instanceBaseIndex;
    }
    return true;
}

bool PhysicsWorld::Sweep(const PhysicsSweepShape& shapeSpec,
    const Vector3f& from,
    const Vector3f& to,
    std::uint32_t layerMask,
    PhysicsHit& outHit,
    NodeId ignoreNodeId) const
{
    outHit = {};
    if (!initialized_ || !physicsSystem_ || layerMask == 0u)
        return false;

    const Vector3f delta = to - from;
    const float dist = delta.Length();
    if (!std::isfinite(dist) || dist <= 1e-6f)
        return false;

    const JPH::ShapeRefC shape = CreateSweepJoltShape(shapeSpec);
    if (!shape)
        return false;

    const JPH::RMat44 startTransform = JPH::RMat44::sTranslation(ToJoltRVec3(from));
    const JPH::RShapeCast shapeCast = JPH::RShapeCast::sFromWorldTransform(
        shape.GetPtr(), JPH::Vec3::sReplicate(1.0f), startTransform, ToJoltVec3(delta));

    JPH::ShapeCastSettings settings;
    settings.mBackFaceModeTriangles = JPH::EBackFaceMode::IgnoreBackFaces;
    settings.mBackFaceModeConvex = JPH::EBackFaceMode::IgnoreBackFaces;
    settings.mReturnDeepestPoint = false;

    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    const LayerMaskBroadPhaseFilter bpFilter(layerMask);
    const LayerMaskObjectFilter objFilter(layerMask);
    const IgnoreNodeBodyFilter bodyFilter(*this, ignoreNodeId);

    physicsSystem_->GetNarrowPhaseQuery().CastShape(
        shapeCast, settings, JPH::RVec3::sZero(), collector, bpFilter, objFilter, bodyFilter);
    if (!collector.HadHit())
        return false;

    const JPH::ShapeCastResult& res = collector.mHit;
    outHit.hit = true;
    outHit.fraction = res.mFraction;
    outHit.distance = res.mFraction * dist;
    outHit.point = FromJoltVec3(res.mContactPointOn2);
    // mPenetrationAxis points from shape 1 into shape 2 -> surface normal of shape 2 is -mPenetrationAxis.
    Vector3f n = FromJoltVec3(-res.mPenetrationAxis);
    if (n.LengthSQ() > 1e-8f)
        n.Normalize();
    else
        n = Vector3f::UNIT_Z;
    outHit.normal = n;
    outHit.slopeDeg = std::acos(std::clamp(outHit.normal.z, -1.0f, 1.0f)) * kRadToDeg;

    if (const auto it = bodyMeta_.find(res.mBodyID2.GetIndexAndSequenceNumber()); it != bodyMeta_.end())
    {
        outHit.nodeId = it->second.nodeId;
        outHit.layer = it->second.layer;
        outHit.instanceIndex = it->second.instanceBaseIndex;
    }
    return true;
}

bool PhysicsWorld::SweepSphere(const Vector3f& from,
    const Vector3f& to,
    float radius,
    std::uint32_t layerMask,
    PhysicsHit& outHit,
    NodeId ignoreNodeId) const
{
    return Sweep(PhysicsSweepShape::Sphere(radius), from, to, layerMask, outHit, ignoreNodeId);
}

bool PhysicsWorld::DropToGround(const Vector3f& xyCenter,
    float startZ,
    float maxDistance,
    float footprintRadiusM,
    float sinkM,
    float maxSlopeDeg,
    Vector3f& outPosition,
    Quaternionf& outAlignedRotation,
    float& outSlopeDeg,
    PhysicsHit* outCenterHit,
    NodeId ignoreNodeId) const
{
    PhysicsHit centerHit;
    if (!Raycast(Vector3f(xyCenter.x, xyCenter.y, startZ), Vector3f(0.0f, 0.0f, -1.0f),
            maxDistance, kPhysicsMaskWorld, centerHit, ignoreNodeId))
        return false;

    float minHitZ = centerHit.point.z;
    Vector3f normalAccum = centerHit.normal;
    float worstSlopeDeg = centerHit.slopeDeg;

    if (footprintRadiusM > 0.05f)
    {
        constexpr std::array<std::pair<float, float>, 4> kRing{{{1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f}}};
        for (const auto& [ox, oy] : kRing)
        {
            PhysicsHit ringHit;
            if (Raycast(Vector3f(xyCenter.x + ox * footprintRadiusM, xyCenter.y + oy * footprintRadiusM, startZ),
                    Vector3f(0.0f, 0.0f, -1.0f), maxDistance, kPhysicsMaskWorld, ringHit, ignoreNodeId))
            {
                minHitZ = (std::min)(minHitZ, ringHit.point.z);
                normalAccum += ringHit.normal;
                worstSlopeDeg = (std::max)(worstSlopeDeg, ringHit.slopeDeg);
            }
        }
    }

    if (normalAccum.LengthSQ() > 1e-8f)
        normalAccum.Normalize();
    else
        normalAccum = Vector3f::UNIT_Z;

    outPosition = Vector3f(xyCenter.x, xyCenter.y, minHitZ - sinkM);
    outAlignedRotation = BuildRotationAlignUpToNormal(normalAccum);
    outSlopeDeg = worstSlopeDeg;
    if (outCenterHit)
        *outCenterHit = centerHit;

    return maxSlopeDeg <= 0.0f || worstSlopeDeg <= maxSlopeDeg;
}

bool PhysicsWorld::SampleTerrainHeight(float worldX, float worldY, float& outHeightZ, Vector3f* outNormal) const
{
    for (const auto& [_, tracked] : trackedNodes_)
    {
        if (tracked.isTerrain && tracked.terrainField && tracked.terrainField->ContainsWorldXY(worldX, worldY))
        {
            outHeightZ = tracked.terrainField->SampleHeight(worldX, worldY);
            if (outNormal)
                *outNormal = tracked.terrainField->SampleNormal(worldX, worldY);
            return true;
        }
    }
    PhysicsHit hit;
    if (Raycast(Vector3f(worldX, worldY, 5000.0f), Vector3f(0.0f, 0.0f, -1.0f), 10000.0f, kPhysicsMaskTerrain, hit))
    {
        outHeightZ = hit.point.z;
        if (outNormal)
            *outNormal = hit.normal;
        return true;
    }
    return false;
}

} // namespace Aurora
