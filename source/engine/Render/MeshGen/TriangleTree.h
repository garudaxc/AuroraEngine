#pragma once
#include "MeshTopology.h"
#include <numeric>

namespace Aurora::MeshGen
{
// Shared median-split index for visibility rays and optional triangle-pair tests.
// Callers supply valid triangle indices when inspecting a damaged mesh.
class TriangleTree
{
    using V = Vector3f;
    struct Node
    {
        AABB bounds;
        int begin, end, left = -1, right = -1;
    };
    const MeshTopology& t;
    std::vector<Node> nodes;
    std::vector<int> order;

public:
    TriangleTree(const MeshTopology& mesh, std::vector<int> faces) : t(mesh), order(std::move(faces))
    {
        Build(0, int(order.size()));
    }
    explicit TriangleTree(const MeshTopology& mesh) : t(mesh), order(t.normals.size())
    {
        std::iota(order.begin(), order.end(), 0);
        Build(0, int(order.size()));
    }

private:
    int Build(int begin, int end);

public:
    template <typename Visitor> bool Visit(const AABB& box, Visitor& visitor, int index = 0) const
    {
        const auto& n = nodes[index];
        for (int axis = 0; axis < 3; ++axis)
            if (box.vMax[axis] < n.bounds.vMin[axis] || box.vMin[axis] > n.bounds.vMax[axis])
                return true;
        if (n.left >= 0)
            return Visit(box, visitor, n.left) && Visit(box, visitor, n.right);
        for (int i = n.begin; i < n.end; ++i)
            if (!visitor(order[i]))
                return false;
        return true;
    }
    bool Hit(int index, const V& p, const V& dir, float radius, float bias) const;
};
} // namespace Aurora::MeshGen
