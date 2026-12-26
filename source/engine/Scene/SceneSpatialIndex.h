#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Scene/AABB.h"
#include "Scene/SceneTypes.h"

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Aurora
{

class Scene;

enum SpatialCategoryMask : std::uint32_t
{
    SPATIAL_NONE      = 0,
    SPATIAL_MODEL     = 1u << 0,
    SPATIAL_INSTANCED = 1u << 1,
    SPATIAL_TERRAIN   = 1u << 2,
    SPATIAL_LIGHT     = 1u << 3,
    SPATIAL_ALL       = 0xFFFFFFFFu,
};

struct SpatialFrustumPlanes
{
    // Normalized planes: dot(plane.xyz, p) + plane.w >= 0 means inside.
    // Order: Left, Right, Bottom, Top, Near, Far.
    Vector4f planes[6]{};

    static SpatialFrustumPlanes FromViewProj(const Matrix4f& viewProj);
};

struct SpatialSyncStats
{
    std::uint32_t dirtyProcessed = 0;
    std::uint32_t reinserted = 0;
    std::uint32_t removed = 0;
};

struct SpatialIndexStats
{
    std::uint32_t indexedNodes = 0;
    std::uint32_t pendingBoundsNodes = 0;
    std::uint32_t treeHeight = 0;
    std::uint32_t lastDirtyFlushed = 0;
    std::uint32_t lastTreeReinserts = 0;
    std::uint32_t lastFrustumTested = 0;
    std::uint32_t lastFrustumPassed = 0;
};

class SceneSpatialIndex
{
public:
    static constexpr std::int32_t kNullNode = -1;

    SceneSpatialIndex() = default;

    // Lazy dirty tracking (O(1), safe to call during high-frequency transform/component edits).
    void MarkNodeDirty(NodeId id);
    void MarkNodeRemoved(NodeId id);
    void Clear();

    // Applies all pending dirty/removed nodes from the scene into the dynamic BVH.
    SpatialSyncStats FlushDirty(const Scene& scene);

    // Direct leaf manipulation (also used by unit tests).
    bool UpsertLeaf(NodeId id, const AABB& tightBounds, std::uint32_t categoryMask);
    bool RemoveLeaf(NodeId id);
    bool Contains(NodeId id) const { return leafByNode_.find(id) != leafByNode_.end(); }
    bool TryGetBounds(NodeId id, AABB& outTightBounds, std::uint32_t* outMask = nullptr) const;

    // Spatial queries
    void QueryFrustum(const SpatialFrustumPlanes& frustum, std::uint32_t mask,
        const std::function<void(NodeId, const AABB&)>& visitor) const;
    void QueryAabb(const AABB& queryBox, std::uint32_t mask,
        const std::function<void(NodeId, const AABB&)>& visitor) const;
    void QuerySphere(const Vector3f& center, float radius, std::uint32_t mask,
        const std::function<void(NodeId, const AABB&)>& visitor) const;
    void QueryRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
        std::uint32_t mask, const std::function<void(NodeId, float tEnter)>& visitor) const;
    void QueryAllOverlaps(float minPenetration,
        const std::function<void(NodeId a, NodeId b, const AABB& overlapBox, float penetration)>& visitor) const;
    void QueryAllOverlaps(float minPenetration, std::uint32_t mask,
        const std::function<void(NodeId a, NodeId b, const AABB& overlapBox, float penetration)>& visitor) const;

    const std::vector<NodeId>& PendingBoundsNodes() const { return pendingBoundsList_; }
    AABB GlobalBounds(std::uint32_t mask = SPATIAL_ALL) const;
    SpatialIndexStats Stats() const;

    static bool IsValidBounds(const AABB& box);

private:
    struct TreeNode
    {
        AABB fatBounds;
        AABB tightBounds;
        NodeId nodeId = InvalidNodeId;
        std::uint32_t categoryMask = SPATIAL_NONE;
        std::int32_t parent = kNullNode;
        std::int32_t left = kNullNode;
        std::int32_t right = kNullNode;
        std::int32_t height = -1; // -1 = free, 0 = leaf, >0 = internal

        bool IsLeaf() const { return left == kNullNode; }
    };

    static AABB MakeFatBounds(const AABB& tight);
    static bool ContainsBounds(const AABB& outer, const AABB& inner);
    static bool IntersectsBounds(const AABB& a, const AABB& b);
    static AABB UnionBounds(const AABB& a, const AABB& b);
    static float SurfaceArea(const AABB& box);

    std::int32_t AllocateNode();
    void FreeNode(std::int32_t index);
    void InsertLeaf(std::int32_t leaf);
    void RemoveLeafInternal(std::int32_t leaf);
    std::int32_t Balance(std::int32_t index);
    void RefitAncestors(std::int32_t index);
    void SetPendingBounds(NodeId id, bool pending);

    std::vector<TreeNode> nodes_;
    std::int32_t root_ = kNullNode;
    std::int32_t freeList_ = kNullNode;
    std::unordered_map<NodeId, std::int32_t> leafByNode_;

    std::unordered_set<NodeId> dirtySet_;
    std::vector<NodeId> dirtyQueue_;
    std::unordered_set<NodeId> removedSet_;
    std::vector<NodeId> removedQueue_;

    std::unordered_set<NodeId> pendingBoundsSet_;
    std::vector<NodeId> pendingBoundsList_;

    mutable std::uint32_t lastDirtyFlushed_ = 0;
    mutable std::uint32_t lastTreeReinserts_ = 0;
    mutable std::uint32_t lastFrustumTested_ = 0;
    mutable std::uint32_t lastFrustumPassed_ = 0;
};

} // namespace Aurora
