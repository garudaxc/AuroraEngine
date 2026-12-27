#include "MeshTopology.h"
#include "Sdf2D.h"

namespace Aurora::MeshGen
{
namespace
{
using V = Vector3f;
using Top = MeshTopology;
struct CornerPlan
{
    int degree = 0;
    bool rounded = false;
    std::array<int, 3> corners{};
    bool NeedsRim() const { return degree > 2 && !rounded; }
};
struct Cut
{
    V in = V::ZERO, out = V::ZERO;
    bool split = false;
};

// Offsets at unit width. A sector spans the faces between two selected edges.
bool PlanCuts(const Top& t, const std::vector<bool>& selected, std::vector<Cut>& cuts, std::vector<CornerPlan>& plans,
              std::string& error)
{
    auto inward = [&](int c) { return V::Cross(t.normals[c / 3], t.Direction(c)); };
    for (auto& fan : t.fans)
    {
        int n = int(fan.size());
        std::vector<int> starts;
        for (int i = 0; i < n; ++i)
            if (selected[fan[i]])
                starts.push_back(i);
        if (starts.empty())
            continue;
        auto& plan = plans[t.Id(fan.front())];
        plan.degree = int(starts.size());
        if (plan.degree == 3)
        {
            plan.rounded = true;
            for (int j = 0; j < 3; ++j)
            {
                plan.corners[j] = fan[starts[j]];
                plan.rounded &= t.SignedAngle(plan.corners[j]) > 0;
            }
        }
        if (starts.size() == 1)
        {
            // End an isolated cut inside a back face. Its two bounding rays
            // keep the neighbouring edges connected, even with a rounded cut.
            auto at = [&](int j) { return fan[(starts[0] + j) % n]; };
            auto left = inward(at(0)), right = inward(Top::Prev(at(n - 1)));
            // Cross the entire planar cap, ignoring its triangulation diagonals.
            int first = 1, last = n - 2;
            auto normal = [&](int i) { return t.normals[at(i) / 3]; };
            while (first <= last && normal(first).Dot(normal(0)) > .999999f)
                ++first;
            while (last >= first && normal(last).Dot(normal(n - 1)) > .999999f)
                --last;
            V a = t.Direction(at(first)), b = t.Direction(at(last + 1));
            float du = a.Dot(left), dv = b.Dot(right);
            int split = -1;
            if (du > 1e-4f && dv > 1e-4f)
            {
                a /= du;
                b /= dv;
                float best = -1e30f;
                for (int i = first; i <= last; ++i)
                {
                    if (normal(i).Dot(normal(first)) < .999999f)
                    {
                        split = -1;
                        break;
                    }
                    V middle = t.Direction(at(i)) + t.Direction(at(i + 1));
                    float score = (a - b).Cross(middle).Dot(normal(i));
                    if (score > best)
                    {
                        best = score;
                        split = i;
                    }
                }
            }
            if (split < 0)
            {
                error = "cannot terminate bevel at " + t.Edge(at(0));
                return false;
            }
            for (int i = 0; i < n; ++i)
                cuts[at(i)] = {i < split ? a : b, i <= split ? a : b, i == split};
            continue;
        }
        for (size_t i = 0; i < starts.size(); ++i)
        {
            int from = starts[i], to = i + 1 < starts.size() ? starts[i + 1] : starts[0] + n;
            V a = inward(fan[from]), b = inward(Top::Prev(fan[(to - 1) % n]));
            float denom = 1 + V::Dot(a, b);
            if (denom <= 1e-5f)
            {
                error = "singular bevel corner at " + t.Edge(fan[from]);
                return false;
            }
            V offset = (a + b) * (1.f / denom);
            for (int j = from; j < to; ++j)
                cuts[fan[j % n]] = {offset, offset, false};
        }
    }
    return true;
}

V Arc(V a, V b, V control, int i, int count)
{
    if (i == 0)
        return a;
    if (i == count)
        return b;
    // Symmetric weights ensure adjacent strips meet bit-for-bit.
    float u = float(count - i) / count, v = float(i) / count;
    return (a * (u * u) + b * (v * v)) + control * (2 * u * v);
}

bool Construct(const Top& t, const std::vector<int>& edges, const std::vector<Cut>& cuts,
               const std::vector<CornerPlan>& plans, const BevelOptions& opt, float width, RawTriangleMesh& out,
               std::string& error)
{
    const auto& src = t.mesh;
    out.materials = src.materials;
    out.processing = src.processing;
    out.processing.beveledEdges += edges.size();
    out.processing.bevelWidth = width;
    auto add = [&](int c, V pos, Vector2f uv)
    {
        unsigned index = unsigned(out.positions.size());
        out.positions.push_back(pos);
        out.uvs.push_back(uv);
        if (!src.masks.empty())
            out.masks.push_back(src.masks[t.Source(c)]);
        return index;
    };
    auto face = [&](unsigned a, unsigned b, unsigned c, uint16_t slot, V normal)
    {
        auto& p = out.positions;
        V cross = V::Cross(p[b] - p[a], p[c] - p[a]);
        if (!(V::Dot(cross, normal) > 1e-10f))
            return false;
        out.triangles.push_back({{a, b, c}, slot});
        return true;
    };
    auto point = [&](int c, bool incoming) { return t.Point(c) + (incoming ? cuts[c].in : cuts[c].out) * width; };
    auto fail = [&](int c)
    {
        error = "bevel width collapses or inverts geometry at " + t.Edge(c);
        return false;
    };
    int s = opt.segments;
    for (int base = 0; base < int(t.twin.size()); base += 3)
    {
        std::vector<unsigned> polygon;
        auto slot = src.triangles[base / 3].matId;
        V normal = t.normals[base / 3];
        for (int c = base; c < base + 3; ++c)
        {
            auto a = point(c, true), b = point(c, false);
            if (!(V::Dot(point(Top::Next(c), true) - b, t.Direction(c)) > 1e-6f))
                return fail(c);
            Vector2f uv = src.uvs.empty() ? Vector2f::ZERO : src.uvs[t.Source(c)];
            for (int j = 0; j <= (cuts[c].split ? s : 0); ++j)
                polygon.push_back(add(c, Arc(a, b, t.Point(c), j, s), uv));
        }
        if (polygon.size() == 3)
        {
            if (!face(polygon[0], polygon[1], polygon[2], slot, normal))
                return fail(base);
        }
        else
        {
            // A concave termination may not be visible from the polygon centroid.
            auto x = t.Direction(base), y = normal.Cross(x);
            std::vector<Vector2f> loop;
            for (auto i : polygon)
            {
                V v = out.positions[i] - t.Point(base);
                loop.emplace_back(v.Dot(x), v.Dot(y));
            }
            std::vector<std::array<unsigned, 3>> triangles;
            if (!TriangulateSimpleLoop(loop, triangles))
                return fail(base);
            for (auto& tri : triangles)
                if (!face(polygon[tri[0]], polygon[tri[1]], polygon[tri[2]], slot, normal))
                    return fail(base);
        }
    }
    struct Rim
    {
        unsigned from, to;
        int corner;
    };
    std::vector<std::vector<Rim>> rims(t.fans.size());
    auto material = [&](int c)
    { return opt.slot.empty() ? src.triangles[c / 3].matId : out.materials.Intern(opt.slot); };
    auto control = [&](int c)
    {
        auto origin = t.Point(c);
        if (plans[t.Id(c)].degree <= 2)
            return origin;
        V a = point(c, false), b = point(Top::Next(t.twin[c]), true), dir = t.Direction(c);
        return origin + dir * V::Dot((a + b) * .5f - origin, dir);
    };
    for (int c : edges)
    {
        int d = t.twin[c];
        auto row = [&](int x, int y, int j, float u, int v)
        {
            V a = point(x, false), b = point(Top::Next(y), true), ctrl = control(x);
            return add(x, Arc(a, b, ctrl, j, s), {u, width * float(v) / s});
        };
        float len = (t.Point(d) - t.Point(c)).Length();
        auto a = row(c, d, 0, 0, 0), b = row(d, c, s, len, 0);
        V n = t.normals[c / 3] + t.normals[d / 3];
        for (int j = 1; j <= s; ++j)
        {
            auto an = row(c, d, j, 0, j), bn = row(d, c, s - j, len, j);
            if (!face(b, a, an, material(c), n) || !face(b, an, bn, material(c), n))
                return fail(c);
            if (plans[t.Id(c)].NeedsRim())
                rims[t.Id(c)].push_back({a, an, c});
            if (plans[t.Id(d)].NeedsRim())
                rims[t.Id(d)].push_back({bn, b, d});
            a = an;
            b = bn;
        }
    }
    // The three strips at a convex corner bound a quadratic triangular
    // Bezier patch. Evaluate its boundary with the strip formula for exact seams.
    for (const auto& plan : plans)
    {
        if (!plan.rounded)
            continue;
        const auto [a, b, c] = plan.corners;
        V p = point(a, false), q = point(b, false), r = point(c, false);
        V pq = control(b), qr = control(c), rp = control(a);
        V n = t.normals[a / 3] + t.normals[b / 3] + t.normals[c / 3];
        unsigned grid[9][9];
        for (int i = 0; i <= s; ++i)
            for (int j = 0; j <= s - i; ++j)
            {
                float u = float(s - i - j) / s, v = float(i) / s, w = float(j) / s;
                V pos;
                if (!j)
                    pos = Arc(p, q, pq, i, s);
                else if (!i)
                    pos = Arc(p, r, rp, j, s);
                else if (i + j == s)
                    pos = Arc(q, r, qr, j, s);
                else
                    pos = p * (u * u) + q * (v * v) + r * (w * w) + pq * (2 * u * v) + qr * (2 * v * w) +
                          rp * (2 * w * u);
                grid[i][j] = add(a, pos, {width * v, width * w});
            }
        for (int i = 0; i < s; ++i)
            for (int j = 0; j < s - i; ++j)
            {
                if (!face(grid[i][j], grid[i + 1][j], grid[i][j + 1], material(a), n))
                    return fail(a);
                if (i + j + 1 < s && !face(grid[i + 1][j], grid[i + 1][j + 1], grid[i][j + 1], material(a), n))
                    return fail(a);
            }
    }
    for (auto& rim : rims)
    {
        if (rim.empty())
            continue;
        V center = V::ZERO, n = V::ZERO;
        for (auto& r : rim)
        {
            center += out.positions[r.from];
            n += t.normals[r.corner / 3];
        }
        int c = rim.front().corner;
        center *= 1.f / float(rim.size());
        // Keep the corner patch on a separate planar chart from the edge strips.
        if (n.LengthSQ() < 1e-10f)
            return fail(c);
        n.Normalize();
        V x = n.Cross(std::abs(n.z) < .9f ? V::UNIT_Z : V::UNIT_X);
        x.Normalize();
        V y = n.Cross(x);
        auto mid = add(c, center, Vector2f::ZERO);
        auto project = [&](unsigned index)
        {
            V p = out.positions[index], delta = p - center;
            return add(c, p, {delta.Dot(x), delta.Dot(y)});
        };
        for (auto& r : rim)
        {
            auto a = project(r.to), b = project(r.from);
            if (!face(mid, a, b, material(c), n))
                return fail(c);
        }
    }
    return Top(out).Build(true, error);
}
} // namespace

bool BevelEdges(RawTriangleMesh& mesh, const BevelOptions& opt, const MeshEvalBudget& budget, std::string& error)
{
    if (opt.segments < 1 || opt.segments > 8 || !(opt.width > 0 && std::isfinite(opt.width)))
    {
        error = "invalid bevel width or segment count";
        return false;
    }
    Top t(mesh);
    if (!t.Build(true, error))
        return false;
    std::vector<bool> selected(t.twin.size());
    std::vector<int> edges;
    for (int c = 0; c < int(t.twin.size()); ++c)
    {
        if (c > t.twin[c])
            continue;
        float a = t.SignedAngle(c);
        if (std::abs(a) < opt.angleDeg || (opt.selection == "convex" && a < 0) || (opt.selection == "concave" && a > 0))
            continue;
        selected[c] = selected[t.twin[c]] = true;
        edges.push_back(c);
    }
    if (edges.empty())
        return true;
    std::vector<Cut> cuts(t.twin.size());
    std::vector<CornerPlan> plans(t.fans.size());
    if (!PlanCuts(t, selected, cuts, plans, error))
        return false;
    size_t verts = t.twin.size() + edges.size() * 2 * (opt.segments + 1),
           tris = mesh.triangles.size() + edges.size() * 2 * opt.segments;
    for (const auto& plan : plans)
    {
        const int k = plan.degree;
        if (k <= 2)
            continue;
        if (plan.rounded)
        {
            verts += (opt.segments + 1) * (opt.segments + 2) / 2;
            tris += opt.segments * opt.segments;
        }
        else
        {
            verts += 1 + 2 * k * opt.segments;
            tris += k * opt.segments;
        }
    }
    for (size_t i = 0; i < cuts.size(); i += 3)
    {
        int split = cuts[i].split + cuts[i + 1].split + cuts[i + 2].split;
        if (split)
        {
            verts += split * opt.segments;
            tris += split * opt.segments;
        }
    }
    if (verts > budget.maxVertices || tris > budget.maxTriangles)
    {
        error = "bevel exceeds mesh budget";
        return false;
    }
    float width = opt.width;
    for (int attempt = 0; attempt < (opt.clampWidth ? 16 : 1); ++attempt, width *= 0.5f)
    {
        RawTriangleMesh result;
        if (Construct(t, edges, cuts, plans, opt, width, result, error))
        {
            mesh = std::move(result);
            error.clear();
            return true;
        }
    }
    return false;
}
} // namespace Aurora::MeshGen
