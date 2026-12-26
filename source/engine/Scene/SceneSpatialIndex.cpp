#include "Scene/SceneSpatialIndex.h"
#include "Scene/InstanceComponent.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include "Scene/SceneNode.h"
#include "Scene/TerrainComponent.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Aurora
{
namespace
{

enum class FrustumClassification : std::uint8_t
{
    Outside = 0,
    Intersect = 1,
    Inside = 2,
};

Vector4f NormalizePlane(float a, float b, float c, float d)
{
    const float len = std::sqrt(a * a + b * b + c * c);
    if (len > 1e-8f)
        return Vector4f(a / len, b / len, c / len, d / len);
    return Vector4f(0.0f, 0.0f, 1.0f, 0.0f);
}

FrustumClassification ClassifyBoundsVsFrustum(const AABB& box, const SpatialFrustumPlanes& frustum)
{
    bool allInside = true;
    for (int i = 0; i < 6; ++i)
    {
        const Vector4f& p = frustum.planes[i];
        const float px = p.x >= 0.0f ? box.vMax.x : box.vMin.x;
        const float py = p.y >= 0.0f ? box.vMax.y : box.vMin.y;
        const float pz = p.z >= 0.0f ? box.vMax.z : box.vMin.z;
        if (p.x * px + p.y * py + p.z * pz + p.w < 0.0f)
            return FrustumClassification::Outside;

        const float nx = p.x >= 0.0f ? box.vMin.x : box.vMax.x;
        const float ny = p.y >= 0.0f ? box.vMin.y : box.vMax.y;
        const float nz = p.z >= 0.0f ? box.vMin.z : box.vMax.z;
        if (p.x * nx + p.y * ny + p.z * nz + p.w < 0.0f)
            allInside = false;
    }
    return allInside ? FrustumClassification::Inside : FrustumClassification::Intersect;
}

bool AabbIntersectsSphere(const AABB& box, const Vector3f& center, float radiusSq)
{
    const float cx = std::clamp(center.x, box.vMin.x, box.vMax.x);
    const float cy = std::clamp(center.y, box.vMin.y, box.vMax.y);
    const float cz = std::clamp(center.z, box.vMin.z, box.vMax.z);
    const float dx = center.x - cx;
    const float dy = center.y - cy;
    const float dz = center.z - cz;
    return (dx * dx + dy * dy + dz * dz) <= radiusSq;
}

bool RayIntersectsAabb(const Vector3f& origin, const Vector3f& dir, float maxDistance,
    const AABB& box, float& outTEnter)
{
    float tMin = 0.0f;
    float tMax = maxDistance;
    const float o[3] = {origin.x, origin.y, origin.z};
    const float d[3] = {dir.x, dir.y, dir.z};
    const float bMin[3] = {box.vMin.x, box.vMin.y, box.vMin.z};
    const float bMax[3] = {box.vMax.x, box.vMax.y, box.vMax.z};
    for (int axis = 0; axis < 3; ++axis)
    {
        if (std::fabs(d[axis]) < 1e-8f)
        {
            if (o[axis] < bMin[axis] || o[axis] > bMax[axis])
                return false;
            continue;
        }
        const float invD = 1.0f / d[axis];
        float t1 = (bMin[axis] - o[axis]) * invD;
        float t2 = (bMax[axis] - o[axis]) * invD;
        if (t1 > t2)
            std::swap(t1, t2);
        tMin = (std::max)(tMin, t1);
        tMax = (std::min)(tMax, t2);
        if (tMin > tMax)
            return false;
    }
    outTEnter = tMin;
    return true;
}

AABB TransformAabbBox(const AABB& local, const Matrix4f& m)
{
    if (local.vMin.x > local.vMax.x || local.vMin.y > local.vMax.y || local.vMin.z > local.vMax.z)
        return AABB();
    AABB out;
    for (int i = 0; i < 8; ++i)
    {
        const Vector3f corner(
            (i & 1) ? local.vMax.x : local.vMin.x,
            (i & 2) ? local.vMax.y : local.vMin.y,
            (i & 4) ? local.vMax.z : local.vMin.z);
        out.Merge(corner * m);
    }
    return out;
}

} // namespace

SpatialFrustumPlanes SpatialFrustumPlanes::FromViewProj(const Matrix4f& vp)
{
    // Aurora row-vector convention: clip = [x, y, z, 1] * VP with depth z in [0, w].
    SpatialFrustumPlanes out{};
    out.planes[0] = NormalizePlane(vp._14 + vp._11, vp._24 + vp._21, vp._34 + vp._31, vp._44 + vp._41); // Left
    out.planes[1] = NormalizePlane(vp._14 - vp._11, vp._24 - vp._21, vp._34 - vp._31, vp._44 - vp._41); // Right
    out.planes[2] = NormalizePlane(vp._14 + vp._12, vp._24 + vp._22, vp._34 + vp._32, vp._44 + vp._42); // Bottom
    out.planes[3] = NormalizePlane(vp._14 - vp._12, vp._24 - vp._22, vp._34 - vp._32, vp._44 - vp._42); // Top
    out.planes[4] = NormalizePlane(vp._13,          vp._23,          vp._33,          vp._43);          // Near
    out.planes[5] = NormalizePlane(vp._14 - vp._13, vp._24 - vp._23, vp._34 - vp._33, vp._44 - vp._43); // Far
    return out;
}

bool SceneSpatialIndex::IsValidBounds(const AABB& box)
{
    return std::isfinite(box.vMin.x) && std::isfinite(box.vMin.y) && std::isfinite(box.vMin.z) &&
           std::isfinite(box.vMax.x) && std::isfinite(box.vMax.y) && std::isfinite(box.vMax.z) &&
           box.vMin.x <= box.vMax.x && box.vMin.y <= box.vMax.y && box.vMin.z <= box.vMax.z;
}

AABB SceneSpatialIndex::MakeFatBounds(const AABB& tight)
{
    const double hx = (static_cast<double>(tight.vMax.x) - static_cast<double>(tight.vMin.x)) * 0.5;
    const double hy = (static_cast<double>(tight.vMax.y) - static_cast<double>(tight.vMin.y)) * 0.5;
    const double hz = (static_cast<double>(tight.vMax.z) - static_cast<double>(tight.vMin.z)) * 0.5;
    const float mx = static_cast<float>((std::min)((std::max)(0.05, hx * 0.15), 1e18));
    const float my = static_cast<float>((std::min)((std::max)(0.05, hy * 0.15), 1e18));
    const float mz = static_cast<float>((std::min)((std::max)(0.05, hz * 0.15), 1e18));
    const AABB fat(tight.vMin - Vector3f(mx, my, mz), tight.vMax + Vector3f(mx, my, mz));
    return IsValidBounds(fat) ? fat : tight;
}

bool SceneSpatialIndex::ContainsBounds(const AABB& outer, const AABB& inner)
{
    return outer.vMin.x <= inner.vMin.x && outer.vMax.x >= inner.vMax.x &&
           outer.vMin.y <= inner.vMin.y && outer.vMax.y >= inner.vMax.y &&
           outer.vMin.z <= inner.vMin.z && outer.vMax.z >= inner.vMax.z;
}

bool SceneSpatialIndex::IntersectsBounds(const AABB& a, const AABB& b)
{
    return a.vMin.x <= b.vMax.x && a.vMax.x >= b.vMin.x &&
           a.vMin.y <= b.vMax.y && a.vMax.y >= b.vMin.y &&
           a.vMin.z <= b.vMax.z && a.vMax.z >= b.vMin.z;
}

AABB SceneSpatialIndex::UnionBounds(const AABB& a, const AABB& b)
{
    return AABB(
        Vector3f((std::min)(a.vMin.x, b.vMin.x), (std::min)(a.vMin.y, b.vMin.y), (std::min)(a.vMin.z, b.vMin.z)),
        Vector3f((std::max)(a.vMax.x, b.vMax.x), (std::max)(a.vMax.y, b.vMax.y), (std::max)(a.vMax.z, b.vMax.z)));
}

float SceneSpatialIndex::SurfaceArea(const AABB& box)
{
    const double dx = (std::max)(0.0, static_cast<double>(box.vMax.x) - static_cast<double>(box.vMin.x));
    const double dy = (std::max)(0.0, static_cast<double>(box.vMax.y) - static_cast<double>(box.vMin.y));
    const double dz = (std::max)(0.0, static_cast<double>(box.vMax.z) - static_cast<double>(box.vMin.z));
    const double area = 2.0 * (dx * dy + dy * dz + dz * dx);
    constexpr double maxFloat = static_cast<double>((std::numeric_limits<float>::max)());
    return static_cast<float>((std::min)(area, maxFloat));
}

void SceneSpatialIndex::Clear()
{
    nodes_.clear();
    root_ = kNullNode;
    freeList_ = kNullNode;
    leafByNode_.clear();
    dirtySet_.clear();
    dirtyQueue_.clear();
    removedSet_.clear();
    removedQueue_.clear();
    pendingBoundsSet_.clear();
    pendingBoundsList_.clear();
    lastDirtyFlushed_ = 0;
    lastTreeReinserts_ = 0;
    lastFrustumTested_ = 0;
    lastFrustumPassed_ = 0;
}

void SceneSpatialIndex::MarkNodeDirty(NodeId id)
{
    if (id == InvalidNodeId)
        return;
    if (dirtySet_.insert(id).second)
        dirtyQueue_.push_back(id);
}

void SceneSpatialIndex::MarkNodeRemoved(NodeId id)
{
    if (id == InvalidNodeId)
        return;
    if (removedSet_.insert(id).second)
        removedQueue_.push_back(id);
}

void SceneSpatialIndex::SetPendingBounds(NodeId id, bool pending)
{
    if (pending)
    {
        if (pendingBoundsSet_.insert(id).second)
            pendingBoundsList_.push_back(id);
    }
    else if (pendingBoundsSet_.erase(id) > 0)
    {
        const auto it = std::find(pendingBoundsList_.begin(), pendingBoundsList_.end(), id);
        if (it != pendingBoundsList_.end())
        {
            *it = pendingBoundsList_.back();
            pendingBoundsList_.pop_back();
        }
    }
}

std::int32_t SceneSpatialIndex::AllocateNode()
{
    if (freeList_ != kNullNode)
    {
        const std::int32_t idx = freeList_;
        freeList_ = nodes_[static_cast<std::size_t>(idx)].parent;
        nodes_[static_cast<std::size_t>(idx)] = TreeNode{};
        return idx;
    }
    const std::int32_t idx = static_cast<std::int32_t>(nodes_.size());
    nodes_.emplace_back();
    return idx;
}

void SceneSpatialIndex::FreeNode(std::int32_t index)
{
    TreeNode& n = nodes_[static_cast<std::size_t>(index)];
    n = TreeNode{};
    n.parent = freeList_;
    n.height = -1;
    freeList_ = index;
}

std::int32_t SceneSpatialIndex::Balance(std::int32_t iA)
{
    TreeNode& A = nodes_[static_cast<std::size_t>(iA)];
    if (A.IsLeaf() || A.height < 2)
        return iA;

    const std::int32_t iB = A.left;
    const std::int32_t iC = A.right;
    TreeNode& B = nodes_[static_cast<std::size_t>(iB)];
    TreeNode& C = nodes_[static_cast<std::size_t>(iC)];
    const std::int32_t balance = C.height - B.height;

    // Rotate C up
    if (balance > 1)
    {
        const std::int32_t iF = C.left;
        const std::int32_t iG = C.right;
        TreeNode& F = nodes_[static_cast<std::size_t>(iF)];
        TreeNode& G = nodes_[static_cast<std::size_t>(iG)];

        C.left = iA;
        C.parent = A.parent;
        A.parent = iC;
        if (C.parent != kNullNode)
        {
            TreeNode& P = nodes_[static_cast<std::size_t>(C.parent)];
            if (P.left == iA)
                P.left = iC;
            else
                P.right = iC;
        }
        else
        {
            root_ = iC;
        }

        if (F.height > G.height)
        {
            C.right = iF;
            A.right = iG;
            G.parent = iA;
            A.fatBounds = UnionBounds(B.fatBounds, G.fatBounds);
            A.tightBounds = UnionBounds(B.tightBounds, G.tightBounds);
            A.categoryMask = B.categoryMask | G.categoryMask;
            A.height = 1 + (std::max)(B.height, G.height);

            C.fatBounds = UnionBounds(A.fatBounds, F.fatBounds);
            C.tightBounds = UnionBounds(A.tightBounds, F.tightBounds);
            C.categoryMask = A.categoryMask | F.categoryMask;
            C.height = 1 + (std::max)(A.height, F.height);
        }
        else
        {
            C.right = iG;
            A.right = iF;
            F.parent = iA;
            A.fatBounds = UnionBounds(B.fatBounds, F.fatBounds);
            A.tightBounds = UnionBounds(B.tightBounds, F.tightBounds);
            A.categoryMask = B.categoryMask | F.categoryMask;
            A.height = 1 + (std::max)(B.height, F.height);

            C.fatBounds = UnionBounds(A.fatBounds, G.fatBounds);
            C.tightBounds = UnionBounds(A.tightBounds, G.tightBounds);
            C.categoryMask = A.categoryMask | G.categoryMask;
            C.height = 1 + (std::max)(A.height, G.height);
        }
        return iC;
    }

    // Rotate B up
    if (balance < -1)
    {
        const std::int32_t iD = B.left;
        const std::int32_t iE = B.right;
        TreeNode& D = nodes_[static_cast<std::size_t>(iD)];
        TreeNode& E = nodes_[static_cast<std::size_t>(iE)];

        B.left = iA;
        B.parent = A.parent;
        A.parent = iB;
        if (B.parent != kNullNode)
        {
            TreeNode& P = nodes_[static_cast<std::size_t>(B.parent)];
            if (P.left == iA)
                P.left = iB;
            else
                P.right = iB;
        }
        else
        {
            root_ = iB;
        }

        if (D.height > E.height)
        {
            B.right = iD;
            A.left = iE;
            E.parent = iA;
            A.fatBounds = UnionBounds(C.fatBounds, E.fatBounds);
            A.tightBounds = UnionBounds(C.tightBounds, E.tightBounds);
            A.categoryMask = C.categoryMask | E.categoryMask;
            A.height = 1 + (std::max)(C.height, E.height);

            B.fatBounds = UnionBounds(A.fatBounds, D.fatBounds);
            B.tightBounds = UnionBounds(A.tightBounds, D.tightBounds);
            B.categoryMask = A.categoryMask | D.categoryMask;
            B.height = 1 + (std::max)(A.height, D.height);
        }
        else
        {
            B.right = iE;
            A.left = iD;
            D.parent = iA;
            A.fatBounds = UnionBounds(C.fatBounds, D.fatBounds);
            A.tightBounds = UnionBounds(C.tightBounds, D.tightBounds);
            A.categoryMask = C.categoryMask | D.categoryMask;
            A.height = 1 + (std::max)(C.height, D.height);

            B.fatBounds = UnionBounds(A.fatBounds, E.fatBounds);
            B.tightBounds = UnionBounds(A.tightBounds, E.tightBounds);
            B.categoryMask = A.categoryMask | E.categoryMask;
            B.height = 1 + (std::max)(A.height, E.height);
        }
        return iB;
    }

    return iA;
}

void SceneSpatialIndex::RefitAncestors(std::int32_t index)
{
    while (index != kNullNode)
    {
        index = Balance(index);
        TreeNode& n = nodes_[static_cast<std::size_t>(index)];
        const TreeNode& L = nodes_[static_cast<std::size_t>(n.left)];
        const TreeNode& R = nodes_[static_cast<std::size_t>(n.right)];
        n.height = 1 + (std::max)(L.height, R.height);
        n.fatBounds = UnionBounds(L.fatBounds, R.fatBounds);
        n.tightBounds = UnionBounds(L.tightBounds, R.tightBounds);
        n.categoryMask = L.categoryMask | R.categoryMask;
        index = n.parent;
    }
}

void SceneSpatialIndex::InsertLeaf(std::int32_t leaf)
{
    if (root_ == kNullNode)
    {
        root_ = leaf;
        nodes_[static_cast<std::size_t>(root_)].parent = kNullNode;
        return;
    }

    const AABB leafBox = nodes_[static_cast<std::size_t>(leaf)].fatBounds;
    std::int32_t index = root_;
    while (!nodes_[static_cast<std::size_t>(index)].IsLeaf())
    {
        const TreeNode& curr = nodes_[static_cast<std::size_t>(index)];
        const std::int32_t left = curr.left;
        const std::int32_t right = curr.right;
        const float area = SurfaceArea(curr.fatBounds);
        const AABB combined = UnionBounds(curr.fatBounds, leafBox);
        const float combinedArea = SurfaceArea(combined);
        const float cost = 2.0f * combinedArea;
        const float inheritanceCost = 2.0f * (combinedArea - area);

        auto childCost = [&](std::int32_t childIdx) -> float {
            const TreeNode& ch = nodes_[static_cast<std::size_t>(childIdx)];
            const float newArea = SurfaceArea(UnionBounds(leafBox, ch.fatBounds));
            if (ch.IsLeaf())
                return newArea + inheritanceCost;
            return (newArea - SurfaceArea(ch.fatBounds)) + inheritanceCost;
        };

        const float costLeft = childCost(left);
        const float costRight = childCost(right);
        if (cost < costLeft && cost < costRight)
            break;
        index = (costLeft < costRight) ? left : right;
    }

    const std::int32_t sibling = index;
    const std::int32_t oldParent = nodes_[static_cast<std::size_t>(sibling)].parent;
    const std::int32_t newParent = AllocateNode();
    // Re-fetch references after AllocateNode() because nodes_ may have reallocated.
    TreeNode& np = nodes_[static_cast<std::size_t>(newParent)];
    TreeNode& sib = nodes_[static_cast<std::size_t>(sibling)];
    TreeNode& lf = nodes_[static_cast<std::size_t>(leaf)];

    np.parent = oldParent;
    np.fatBounds = UnionBounds(lf.fatBounds, sib.fatBounds);
    np.tightBounds = UnionBounds(lf.tightBounds, sib.tightBounds);
    np.categoryMask = lf.categoryMask | sib.categoryMask;
    np.height = sib.height + 1;
    np.left = sibling;
    np.right = leaf;
    sib.parent = newParent;
    lf.parent = newParent;

    if (oldParent != kNullNode)
    {
        TreeNode& op = nodes_[static_cast<std::size_t>(oldParent)];
        if (op.left == sibling)
            op.left = newParent;
        else
            op.right = newParent;
    }
    else
    {
        root_ = newParent;
    }

    RefitAncestors(newParent);
}

void SceneSpatialIndex::RemoveLeafInternal(std::int32_t leaf)
{
    if (leaf == root_)
    {
        root_ = kNullNode;
        return;
    }

    const std::int32_t parent = nodes_[static_cast<std::size_t>(leaf)].parent;
    const std::int32_t grandParent = nodes_[static_cast<std::size_t>(parent)].parent;
    const std::int32_t sibling = (nodes_[static_cast<std::size_t>(parent)].left == leaf)
        ? nodes_[static_cast<std::size_t>(parent)].right
        : nodes_[static_cast<std::size_t>(parent)].left;

    if (grandParent != kNullNode)
    {
        TreeNode& gp = nodes_[static_cast<std::size_t>(grandParent)];
        if (gp.left == parent)
            gp.left = sibling;
        else
            gp.right = sibling;
        nodes_[static_cast<std::size_t>(sibling)].parent = grandParent;
        FreeNode(parent);
        RefitAncestors(grandParent);
    }
    else
    {
        root_ = sibling;
        nodes_[static_cast<std::size_t>(sibling)].parent = kNullNode;
        FreeNode(parent);
    }
}

bool SceneSpatialIndex::UpsertLeaf(NodeId id, const AABB& tightBounds, std::uint32_t categoryMask)
{
    if (id == InvalidNodeId || categoryMask == SPATIAL_NONE || !IsValidBounds(tightBounds))
    {
        RemoveLeaf(id);
        return false;
    }

    const auto it = leafByNode_.find(id);
    if (it != leafByNode_.end())
    {
        const std::int32_t idx = it->second;
        TreeNode& leaf = nodes_[static_cast<std::size_t>(idx)];
        if (ContainsBounds(leaf.fatBounds, tightBounds))
        {
            const bool maskChanged = leaf.categoryMask != categoryMask;
            leaf.tightBounds = tightBounds;
            leaf.categoryMask = categoryMask;
            // Propagate tightBounds / categoryMask changes cheaply without structural reinsertion.
            std::int32_t p = leaf.parent;
            while (p != kNullNode)
            {
                TreeNode& pn = nodes_[static_cast<std::size_t>(p)];
                const TreeNode& L = nodes_[static_cast<std::size_t>(pn.left)];
                const TreeNode& R = nodes_[static_cast<std::size_t>(pn.right)];
                pn.tightBounds = UnionBounds(L.tightBounds, R.tightBounds);
                if (maskChanged)
                    pn.categoryMask = L.categoryMask | R.categoryMask;
                p = pn.parent;
            }
            return false; // No structural reinsert
        }

        RemoveLeafInternal(idx);
        TreeNode& updated = nodes_[static_cast<std::size_t>(idx)];
        updated.tightBounds = tightBounds;
        updated.fatBounds = MakeFatBounds(tightBounds);
        updated.categoryMask = categoryMask;
        updated.parent = kNullNode;
        updated.left = kNullNode;
        updated.right = kNullNode;
        updated.height = 0;
        InsertLeaf(idx);
        return true;
    }

    const std::int32_t idx = AllocateNode();
    TreeNode& leaf = nodes_[static_cast<std::size_t>(idx)];
    leaf.nodeId = id;
    leaf.tightBounds = tightBounds;
    leaf.fatBounds = MakeFatBounds(tightBounds);
    leaf.categoryMask = categoryMask;
    leaf.height = 0;
    leafByNode_.emplace(id, idx);
    InsertLeaf(idx);
    return true;
}

bool SceneSpatialIndex::RemoveLeaf(NodeId id)
{
    const auto it = leafByNode_.find(id);
    if (it == leafByNode_.end())
        return false;
    const std::int32_t idx = it->second;
    leafByNode_.erase(it);
    RemoveLeafInternal(idx);
    FreeNode(idx);
    return true;
}

bool SceneSpatialIndex::TryGetBounds(NodeId id, AABB& outTightBounds, std::uint32_t* outMask) const
{
    const auto it = leafByNode_.find(id);
    if (it == leafByNode_.end())
        return false;
    const TreeNode& n = nodes_[static_cast<std::size_t>(it->second)];
    outTightBounds = n.tightBounds;
    if (outMask)
        *outMask = n.categoryMask;
    return true;
}

SpatialSyncStats SceneSpatialIndex::FlushDirty(const Scene& scene)
{
    SpatialSyncStats stats{};
    if (removedQueue_.empty() && dirtyQueue_.empty())
    {
        lastDirtyFlushed_ = 0;
        lastTreeReinserts_ = 0;
        return stats;
    }

    for (NodeId id : removedQueue_)
    {
        SetPendingBounds(id, false);
        if (RemoveLeaf(id))
            ++stats.removed;
    }
    removedQueue_.clear();
    removedSet_.clear();

    std::vector<NodeId> batch = std::move(dirtyQueue_);
    dirtyQueue_.clear();
    dirtySet_.clear();

    for (NodeId id : batch)
    {
        ++stats.dirtyProcessed;
        const SceneNode* node = scene.FindById(id);
        if (!node || !node->IsActiveInHierarchy())
        {
            SetPendingBounds(id, false);
            if (RemoveLeaf(id))
                ++stats.removed;
            continue;
        }

        std::uint32_t mask = SPATIAL_NONE;
        AABB worldBounds;
        bool pendingModelBounds = false;

        if (const auto* model = node->GetComponent<ModelComponent>())
        {
            if (model->IsEnabled() && model->visible_)
            {
                mask |= SPATIAL_MODEL;
                const auto* inst = node->GetComponent<InstanceComponent>();
                const bool hasActiveInst = inst && inst->IsEnabled();
                if (hasActiveInst)
                    mask |= SPATIAL_INSTANCED;
                const bool protoHasBounds = IsValidBounds(model->LocalBounds());
                const AABB mb = node->WorldBounds(false);
                if (IsValidBounds(mb))
                    worldBounds.Merge(mb);
                if (model->source_ != ModelSource::Empty &&
                    (model->geometryDirty_ || !protoHasBounds))
                {
                    pendingModelBounds = true;
                }
            }
        }
        if (const auto* terrain = node->GetComponent<TerrainComponent>())
        {
            if (terrain->IsEnabled() && terrain->visible_)
            {
                mask |= SPATIAL_TERRAIN;
                const AABB tb = TransformAabbBox(terrain->LocalBounds(), node->WorldMatrix());
                if (IsValidBounds(tb))
                    worldBounds.Merge(tb);
            }
        }
        if (const auto* light = node->GetComponent<LightComponent>())
        {
            if (light->IsEnabled())
            {
                mask |= SPATIAL_LIGHT;
                if (light->lightType_ != LightType::Directional && !IsValidBounds(worldBounds) &&
                    (mask & (SPATIAL_MODEL | SPATIAL_TERRAIN)) == 0u)
                {
                    const Vector3f wp = node->WorldPosition();
                    const float r = (std::max)(0.25f, light->range_);
                    worldBounds.Merge(AABB(wp - Vector3f(r, r, r), wp + Vector3f(r, r, r)));
                }
            }
        }

        SetPendingBounds(id, pendingModelBounds);
        if (mask != SPATIAL_NONE && IsValidBounds(worldBounds))
        {
            if (UpsertLeaf(id, worldBounds, mask))
                ++stats.reinserted;
        }
        else
        {
            if (RemoveLeaf(id))
                ++stats.removed;
        }
    }

    lastDirtyFlushed_ = stats.dirtyProcessed;
    lastTreeReinserts_ = stats.reinserted;
    return stats;
}

void SceneSpatialIndex::QueryFrustum(const SpatialFrustumPlanes& frustum, std::uint32_t mask,
    const std::function<void(NodeId, const AABB&)>& visitor) const
{
    lastFrustumTested_ = 0;
    lastFrustumPassed_ = 0;
    if (root_ == kNullNode || !visitor || mask == SPATIAL_NONE)
        return;

    struct StackItem
    {
        std::int32_t index;
        bool parentFullyInside;
    };
    std::vector<StackItem> stack;
    stack.reserve(128);
    stack.push_back({root_, false});

    while (!stack.empty())
    {
        const StackItem item = stack.back();
        stack.pop_back();
        const TreeNode& n = nodes_[static_cast<std::size_t>(item.index)];
        if ((n.categoryMask & mask) == 0u)
            continue;

        bool inside = item.parentFullyInside;
        if (!inside)
        {
            ++lastFrustumTested_;
            const FrustumClassification cls = ClassifyBoundsVsFrustum(
                n.IsLeaf() ? n.tightBounds : n.fatBounds, frustum);
            if (cls == FrustumClassification::Outside)
                continue;
            inside = (cls == FrustumClassification::Inside);
        }

        if (n.IsLeaf())
        {
            ++lastFrustumPassed_;
            visitor(n.nodeId, n.tightBounds);
        }
        else
        {
            stack.push_back({n.left, inside});
            stack.push_back({n.right, inside});
        }
    }
}

void SceneSpatialIndex::QueryAabb(const AABB& queryBox, std::uint32_t mask,
    const std::function<void(NodeId, const AABB&)>& visitor) const
{
    if (root_ == kNullNode || !visitor || mask == SPATIAL_NONE || !IsValidBounds(queryBox))
        return;

    std::vector<std::int32_t> stack;
    stack.reserve(128);
    stack.push_back(root_);
    while (!stack.empty())
    {
        const std::int32_t idx = stack.back();
        stack.pop_back();
        const TreeNode& n = nodes_[static_cast<std::size_t>(idx)];
        if ((n.categoryMask & mask) == 0u)
            continue;
        if (!IntersectsBounds(n.IsLeaf() ? n.tightBounds : n.fatBounds, queryBox))
            continue;
        if (n.IsLeaf())
        {
            visitor(n.nodeId, n.tightBounds);
        }
        else
        {
            stack.push_back(n.left);
            stack.push_back(n.right);
        }
    }
}

void SceneSpatialIndex::QuerySphere(const Vector3f& center, float radius, std::uint32_t mask,
    const std::function<void(NodeId, const AABB&)>& visitor) const
{
    if (root_ == kNullNode || !visitor || mask == SPATIAL_NONE ||
        !std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z) ||
        !std::isfinite(radius) || radius < 0.0f)
        return;
    const float radiusSq = radius * radius;
    std::vector<std::int32_t> stack;
    stack.reserve(128);
    stack.push_back(root_);
    while (!stack.empty())
    {
        const std::int32_t idx = stack.back();
        stack.pop_back();
        const TreeNode& n = nodes_[static_cast<std::size_t>(idx)];
        if ((n.categoryMask & mask) == 0u)
            continue;
        if (!AabbIntersectsSphere(n.IsLeaf() ? n.tightBounds : n.fatBounds, center, radiusSq))
            continue;
        if (n.IsLeaf())
        {
            visitor(n.nodeId, n.tightBounds);
        }
        else
        {
            stack.push_back(n.left);
            stack.push_back(n.right);
        }
    }
}

void SceneSpatialIndex::QueryRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
    std::uint32_t mask, const std::function<void(NodeId, float tEnter)>& visitor) const
{
    if (root_ == kNullNode || !visitor || mask == SPATIAL_NONE ||
        !std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
        !std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z) ||
        !std::isfinite(maxDistance) || maxDistance < 0.0f)
        return;
    const float lenSq = direction.LengthSQ();
    if (!std::isfinite(lenSq) || lenSq <= 1e-12f)
        return;
    const Vector3f dir = direction * (1.0f / std::sqrt(lenSq));

    std::vector<std::int32_t> stack;
    stack.reserve(128);
    stack.push_back(root_);
    while (!stack.empty())
    {
        const std::int32_t idx = stack.back();
        stack.pop_back();
        const TreeNode& n = nodes_[static_cast<std::size_t>(idx)];
        if ((n.categoryMask & mask) == 0u)
            continue;
        float tEnter = 0.0f;
        if (!RayIntersectsAabb(origin, dir, maxDistance, n.IsLeaf() ? n.tightBounds : n.fatBounds, tEnter))
            continue;
        if (n.IsLeaf())
        {
            visitor(n.nodeId, tEnter);
        }
        else
        {
            stack.push_back(n.left);
            stack.push_back(n.right);
        }
    }
}

void SceneSpatialIndex::QueryAllOverlaps(float minPenetration,
    const std::function<void(NodeId a, NodeId b, const AABB& overlapBox, float penetration)>& visitor) const
{
    QueryAllOverlaps(minPenetration, SPATIAL_ALL, visitor);
}

void SceneSpatialIndex::QueryAllOverlaps(float minPenetration, std::uint32_t mask,
    const std::function<void(NodeId a, NodeId b, const AABB& overlapBox, float penetration)>& visitor) const
{
    if (root_ == kNullNode || !visitor || mask == SPATIAL_NONE || leafByNode_.size() < 2u)
        return;

    std::vector<std::int32_t> stack;
    stack.reserve(128);
    for (const auto& [nodeIdA, leafIdxA] : leafByNode_)
    {
        const TreeNode& leafA = nodes_[static_cast<std::size_t>(leafIdxA)];
        if ((leafA.categoryMask & mask) == 0u)
            continue;
        const AABB& boxA = leafA.tightBounds;
        stack.clear();
        stack.push_back(root_);
        while (!stack.empty())
        {
            const std::int32_t idx = stack.back();
            stack.pop_back();
            const TreeNode& n = nodes_[static_cast<std::size_t>(idx)];
            if ((n.categoryMask & mask) == 0u)
                continue;
            if (!IntersectsBounds(n.IsLeaf() ? n.tightBounds : n.fatBounds, boxA))
                continue;
            if (n.IsLeaf())
            {
                if (n.nodeId <= nodeIdA)
                    continue;
                const AABB& boxB = n.tightBounds;
                const Vector3f lo(
                    (std::max)(boxA.vMin.x, boxB.vMin.x),
                    (std::max)(boxA.vMin.y, boxB.vMin.y),
                    (std::max)(boxA.vMin.z, boxB.vMin.z));
                const Vector3f hi(
                    (std::min)(boxA.vMax.x, boxB.vMax.x),
                    (std::min)(boxA.vMax.y, boxB.vMax.y),
                    (std::min)(boxA.vMax.z, boxB.vMax.z));
                const Vector3f size = hi - lo;
                const float pen = (std::min)({size.x, size.y, size.z});
                if (pen >= minPenetration)
                    visitor(nodeIdA, n.nodeId, AABB(lo, hi), pen);
            }
            else
            {
                stack.push_back(n.left);
                stack.push_back(n.right);
            }
        }
    }
}

AABB SceneSpatialIndex::GlobalBounds(std::uint32_t mask) const
{
    if (root_ == kNullNode || mask == SPATIAL_NONE)
        return AABB();
    if (mask == SPATIAL_ALL)
        return nodes_[static_cast<std::size_t>(root_)].tightBounds;

    AABB merged;
    std::vector<std::int32_t> stack;
    stack.reserve(128);
    stack.push_back(root_);
    while (!stack.empty())
    {
        const std::int32_t idx = stack.back();
        stack.pop_back();
        const TreeNode& n = nodes_[static_cast<std::size_t>(idx)];
        if ((n.categoryMask & mask) == 0u)
            continue;
        if (n.IsLeaf())
        {
            merged.Merge(n.tightBounds);
        }
        else
        {
            stack.push_back(n.left);
            stack.push_back(n.right);
        }
    }
    return merged;
}

SpatialIndexStats SceneSpatialIndex::Stats() const
{
    SpatialIndexStats s{};
    s.indexedNodes = static_cast<std::uint32_t>(leafByNode_.size());
    s.pendingBoundsNodes = static_cast<std::uint32_t>(pendingBoundsList_.size());
    s.treeHeight = root_ != kNullNode ? static_cast<std::uint32_t>(nodes_[static_cast<std::size_t>(root_)].height) : 0u;
    s.lastDirtyFlushed = lastDirtyFlushed_;
    s.lastTreeReinserts = lastTreeReinserts_;
    s.lastFrustumTested = lastFrustumTested_;
    s.lastFrustumPassed = lastFrustumPassed_;
    return s;
}

} // namespace Aurora
