#include "TriangleTree.h"

namespace Aurora::MeshGen
{
int TriangleTree::Build(int begin, int end)
{
    int id = int(nodes.size());
    Node n{};
    n.begin = begin;
    n.end = end;
    for (int i = begin; i < end; ++i)
        for (int j = 0; j < 3; ++j)
            n.bounds.Merge(t.Point(3 * order[i] + j));
    nodes.push_back(n);
    if (end - begin > 8)
    {
        auto size = n.bounds.vMax - n.bounds.vMin;
        int axis = size.x > size.y ? 0 : 1;
        if (size.z > size[axis])
            axis = 2;
        auto center = [&](int i) { return t.Point(3 * i)[axis] + t.Point(3 * i + 1)[axis] + t.Point(3 * i + 2)[axis]; };
        int mid = (begin + end) / 2;
        std::nth_element(order.begin() + begin, order.begin() + mid, order.begin() + end,
                         [&](int a, int b) { return center(a) < center(b); });
        int left = Build(begin, mid), right = Build(mid, end);
        nodes[id].left = left;
        nodes[id].right = right;
    }
    return id;
}

bool TriangleTree::Hit(int index, const V& p, const V& dir, float radius, float bias) const
{
    auto& n = nodes[index];
    float lo = bias, hi = radius;
    for (int i = 0; i < 3; ++i)
    {
        float a = n.bounds.vMin[i] - p[i], b = n.bounds.vMax[i] - p[i];
        if (std::abs(dir[i]) < 1e-9f)
        {
            if (a > 0 || b < 0)
                return false;
            continue;
        }
        a /= dir[i];
        b /= dir[i];
        if (a > b)
            std::swap(a, b);
        lo = (std::max)(lo, a);
        hi = (std::min)(hi, b);
        if (hi < lo)
            return false;
    }
    if (n.left >= 0)
        return Hit(n.left, p, dir, radius, bias) || Hit(n.right, p, dir, radius, bias);
    for (int i = n.begin; i < n.end; ++i)
    {
        int c = 3 * order[i];
        V a = t.Point(c), u = t.Point(c + 1) - a, v = t.Point(c + 2) - a;
        V h = dir.Cross(v);
        float det = u.Dot(h);
        if (std::abs(det) < 1e-12f)
            continue;
        V s = p - a;
        float x = s.Dot(h) / det;
        if (x < 0 || x > 1)
            continue;
        V q = s.Cross(u);
        float y = dir.Dot(q) / det;
        if (y < 0 || x + y > 1)
            continue;
        float dist = v.Dot(q) / det;
        if (dist > bias && dist <= radius)
            return true;
    }
    return false;
}

} // namespace Aurora::MeshGen
