#include "MeshQuality.h"
#include "TriangleTree.h"
#include <map>

namespace Aurora::MeshGen
{
using Issue = MeshIssue;
void MeshQuality::Record(Issue kind, int corner, int otherFace, int vertex)
{
    const auto i = unsigned(kind);
    ++counts[i];
    if (locations[i].size() < 32)
        locations[i].push_back({corner, otherFace, vertex});
    if (corner >= 0)
        faceIssues[corner / 3] |= 1u << i;
    if (otherFace >= 0)
        faceIssues[otherFace] |= 1u << i;
}

namespace
{
using D = Vector3<double>;
using Triangle = std::array<D, 3>;
D Precise(Vector3f p) { return {p.x, p.y, p.z}; }

struct Range
{
    double lo = 1e300, hi = -1e300;
    void Add(double v)
    {
        lo = (std::min)(lo, v);
        hi = (std::max)(hi, v);
    }
    double Overlap(const Range& b) const { return (std::min)(hi, b.hi) - (std::max)(lo, b.lo); }
};
Range Project(const Triangle& tri, const D& axis)
{
    Range span;
    for (auto& p : tri)
        span.Add(p.Dot(axis));
    return span;
}
// For coplanar triangles use strict planar overlap, excluding a shared edge or point.
bool CoplanarOverlap(const Triangle& a, const Triangle& b, const D& n, double eps)
{
    for (auto tri : {&a, &b})
        for (int i = 0; i < 3; ++i)
        {
            D axis = n.Cross((*tri)[(i + 1) % 3] - (*tri)[i]);
            if (Project(a, axis).Overlap(Project(b, axis)) <= eps * std::sqrt(axis.LengthSQ()))
                return false;
        }
    return true;
}
// Clip the triangle to the other plane and project the segment on the planes' intersection line.
Range Slice(const Triangle& a, const D& origin, const D& normal, const D& line, double eps)
{
    Range span;
    for (int i = 0; i < 3; ++i)
    {
        auto& p = a[i];
        auto& q = a[(i + 1) % 3];
        double x = (p - origin).Dot(normal), y = (q - origin).Dot(normal);
        if (std::abs(x) <= eps)
            span.Add(p.Dot(line));
        if ((x > eps && y < -eps) || (x < -eps && y > eps))
            span.Add((p + (q - p) * (x / (x - y))).Dot(line));
    }
    return span;
}
bool Intersect(const MeshTopology& t, int x, int y)
{
    Triangle a, b;
    int shared = 0;
    D origin = Precise(t.Point(x));
    double scale = 0;
    for (int i = 0; i < 3; ++i)
    {
        a[i] = Precise(t.Point(x + i)) - origin;
        b[i] = Precise(t.Point(y + i)) - origin;
        scale = (std::max)({scale, a[i].LengthSQ(), b[i].LengthSQ()});
        for (int j = 0; j < 3; ++j)
            shared += t.Id(x + i) == t.Id(y + j);
    }
    if (shared == 3)
        return false; // Reported as duplicate geometry.
    D u = a[1].Cross(a[2]), v = (b[1] - b[0]).Cross(b[2] - b[0]);
    u /= std::sqrt(u.LengthSQ());
    v /= std::sqrt(v.LengthSQ());
    D line = u.Cross(v);
    const double eps = std::sqrt(scale) * 1e-9;
    if (line.LengthSQ() < 1e-20)
        return std::abs(b[0].Dot(u)) <= eps && CoplanarOverlap(a, b, u, eps);
    if (shared >= 2)
        return false;
    line /= std::sqrt(line.LengthSQ());
    return Slice(a, b[0], v, line, eps).Overlap(Slice(b, a[0], u, line, eps)) > eps;
}
void CheckIntersections(const MeshTopology& t, const std::vector<int>& valid, size_t budget, MeshQuality& result)
{
    TriangleTree tree(t, valid);
    for (int f : valid)
    {
        AABB box;
        for (int i = 0; i < 3; ++i)
            box.Merge(t.Point(f * 3 + i));
        auto visit = [&](int other)
        {
            if (other <= f)
                return true;
            if (result.pairs == budget)
                return false;
            ++result.pairs;
            if (Intersect(t, f * 3, other * 3))
                result.Record(Issue::Intersection, 3 * f, other);
            return true;
        };
        if (!tree.Visit(box, visit))
        {
            result.complete = false;
            return;
        }
    }
}

class CornerSets
{
    std::vector<int> parent;

public:
    explicit CornerSets(size_t count) : parent(count) { std::iota(parent.begin(), parent.end(), 0); }
    int Find(int c)
    {
        while (parent[c] != c)
        {
            parent[c] = parent[parent[c]];
            c = parent[c];
        }
        return c;
    }
    void Join(int a, int b) { parent[Find(a)] = Find(b); }
};

void CheckEdges(const MeshTopology& t, const QualityOptions& options, MeshQuality& result)
{
    using Top = MeshTopology;
    const auto& mesh = t.mesh;
    std::vector<int> corners;
    for (auto& fan : t.fans)
        corners.insert(corners.end(), fan.begin(), fan.end());
    auto key = [&](int c)
    {
        int a = t.Id(c), b = t.Id(Top::Next(c));
        return std::make_pair((std::min)(a, b), (std::max)(a, b));
    };
    std::sort(corners.begin(), corners.end(),
              [&](int a, int b)
              {
                  auto ka = key(a), kb = key(b);
                  return ka == kb ? a < b : ka < kb;
              });
    CornerSets sets(mesh.triangles.size() * 3);
    for (size_t i = 0, end; i < corners.size(); i = end)
    {
        ++result.edges;
        int c = corners[i], next = Top::Next(c);
        float length = (t.Point(c) - t.Point(next)).Length();
        result.longestEdge = (std::max)(length, result.longestEdge);
        end = i + 1;
        while (end < corners.size() && key(corners[end]) == key(c))
            ++end;
        int other = end - i > 1 ? corners[i + 1] / 3 : -1;
        if (options.maxEdge > 0 && length > options.maxEdge)
            result.Record(Issue::LongEdge, c, other);
        if (end - i == 1)
            result.Record(Issue::Boundary, c);
        if (end - i > 2)
            result.Record(Issue::NonManifoldEdge, c, other);
        for (auto j = i + 1; j < end; ++j)
        {
            int d = corners[j], dn = Top::Next(d);
            if (t.Id(d) != t.Id(c))
                std::swap(d, dn);
            else if (end - i == 2)
                result.Record(Issue::Winding, c, other);
            sets.Join(c, d);
            sets.Join(next, dn);
            if (end - i > 2)
            {
                result.faceIssues[d / 3] |= 1u << unsigned(Issue::NonManifoldEdge);
                continue;
            }
            if (mesh.triangles[c / 3].matId != mesh.triangles[d / 3].matId)
                ++result.materialEdges;
            if (!mesh.uvs.empty())
            {
                auto differs = [&](int a, int b)
                {
                    auto delta = mesh.uvs[t.Source(a)] - mesh.uvs[t.Source(b)];
                    return delta.x * delta.x + delta.y * delta.y > 1e-12f;
                };
                if (differs(c, d) || differs(next, dn))
                    ++result.uvSeams;
            }
        }
    }
    for (auto& fan : t.fans)
    {
        if (fan.empty())
            continue;
        for (int c : fan)
            if (sets.Find(c) != sets.Find(fan[0]))
            {
                result.Record(Issue::DisconnectedFan, fan[0], c / 3);
                break;
            }
    }
}
} // namespace

bool DiagnoseMesh(const RawTriangleMesh& mesh, const QualityOptions& options, MeshQuality& r, std::string& error)
{
    r = {};
    MeshTopology t(mesh);
    if (!t.IndexPositions(error))
        return false;
    r.weldedVertices = t.fans.size();
    r.faceIssues.resize(mesh.triangles.size());
    std::vector<bool> used(mesh.positions.size());
    std::vector<int> valid;
    std::map<std::array<int, 3>, int> unique;
    for (int f = 0; f < int(mesh.triangles.size()); ++f)
    {
        int c = f * 3;
        auto& idx = mesh.triangles[f].idx;
        if (*std::max_element(idx.begin(), idx.end()) >= mesh.positions.size())
        {
            r.Record(Issue::InvalidIndex, c);
            continue;
        }
        for (auto i : idx)
            used[i] = true;
        auto p = t.Point(c), q = t.Point(c + 1), s = t.Point(c + 2);
        float twiceArea = (q - p).Cross(s - p).Length();
        if (!(twiceArea > 1e-10f) || !std::isfinite(twiceArea))
        {
            r.Record(Issue::Degenerate, c);
            continue;
        }
        r.area += 0.5 * twiceArea;
        r.signedVolume += Precise(p).Dot(Precise(q).Cross(Precise(s))) / 6.;
        valid.push_back(f);
        std::array<int, 3> key = {t.Id(c), t.Id(c + 1), t.Id(c + 2)};
        std::sort(key.begin(), key.end());
        auto [it, inserted] = unique.emplace(key, f);
        if (!inserted)
            r.Record(Issue::Duplicate, c, it->second);
        float smallest = MinAngleDeg(p, q, s);
        for (int j = c; j < c + 3; ++j)
            t.fans[t.Id(j)].push_back(j);
        r.minAngleDeg = (std::min)(smallest, r.minAngleDeg);
        if (smallest < options.minAngleDeg)
            r.Record(Issue::Thin, c);
        if (!mesh.uvs.empty())
        {
            auto u = mesh.uvs[idx[1]] - mesh.uvs[idx[0]], v = mesh.uvs[idx[2]] - mesh.uvs[idx[0]];
            float det = u.x * v.y - u.y * v.x;
            if (!std::isfinite(det))
                r.Record(Issue::InvalidUV, c);
            else if (std::abs(det) < 1e-12f)
                r.Record(Issue::CollapsedUV, c);
        }
    }
    for (int i = 0; i < int(used.size()); ++i)
        if (!used[i])
            r.Record(Issue::Unused, -1, -1, i);
    CheckEdges(t, options, r);
    if (options.intersections)
        CheckIntersections(t, valid, options.pairBudget, r);
    r.topologyValid = !valid.empty() && !r.Count(Issue::InvalidIndex) && !r.Count(Issue::Degenerate) &&
                      !r.Count(Issue::Duplicate) && !r.Count(Issue::Winding) && !r.Count(Issue::NonManifoldEdge) &&
                      !r.Count(Issue::DisconnectedFan);
    r.closed = r.topologyValid && !r.Count(Issue::Boundary);
    r.passed = r.complete && r.topologyValid && (!options.requireClosed || r.closed) && !r.Count(Issue::Intersection) &&
               !r.Count(Issue::InvalidUV);
    if (valid.empty())
        r.minAngleDeg = 0;
    return true;
}
} // namespace Aurora::MeshGen
