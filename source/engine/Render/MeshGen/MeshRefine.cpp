#include "MeshRefine.h"
#include "MeshTopology.h"

namespace Aurora::MeshGen
{
namespace
{
using Top = MeshTopology;
using Selection = RefineOptions::Selection;
constexpr unsigned Unsplit = ~0u;

// Split edges incident to the feature, including edges going into a flat face.
// Splitting just the crease itself would leave the interpolation distance unchanged.
std::vector<bool> Select(const Top& t, const RefineOptions& p)
{
    std::vector<bool> marked(t.fans.size()), split(t.twin.size());
    if (p.selection == Selection::Mask)
    {
        for (size_t i = 0; i < t.ids.size(); ++i)
            if (t.mesh.masks[i][p.channel] >= p.threshold)
                marked[t.ids[i]] = true;
    }
    if (p.selection == Selection::Crease || p.selection == Selection::Boundary)
    {
        for (int c = 0; c < int(t.twin.size()); ++c)
        {
            int d = t.twin[c];
            if (p.selection == Selection::Boundary ? d < 0 : (d > c && std::abs(t.SignedAngle(c)) >= p.angleDeg))
                marked[t.Id(c)] = marked[t.Id(Top::Next(c))] = true;
        }
    }
    for (int f = 0; f < int(t.normals.size()); ++f)
    {
        int base = 3 * f;
        if (p.selection == Selection::Bounds)
        {
            AABB box;
            for (int i = 0; i < 3; ++i)
                box.Merge(t.Point(base + i));
            bool overlap = true;
            for (int i = 0; i < 3; ++i)
                if (box.vMax[i] < p.lower[i] || box.vMin[i] > p.upper[i])
                    overlap = false;
            if (!overlap)
                continue;
        }
        for (int c = base; c < base + 3; ++c)
        {
            int d = Top::Next(c);
            if (p.selection != Selection::Bounds && p.selection != Selection::All && !marked[t.Id(c)] &&
                !marked[t.Id(d)])
                continue;
            if ((t.Point(c) - t.Point(d)).LengthSQ() <= p.maxEdge * p.maxEdge)
                continue;
            split[c] = true;
            if (t.twin[c] >= 0)
                split[t.twin[c]] = true;
        }
    }
    return split;
}

// Split a flat rectangular strip across its long sides, not along the
// triangulation diagonal. Only change the diagonal when both geometry and
// corner attributes are affine, so this cannot smooth a crease or a UV seam.
struct Strip
{
    int side = -1, opposite = -1;
};
std::vector<Strip> PairStrips(const Top& t, std::vector<bool>& split)
{
    const auto& m = t.mesh;
    std::vector<Strip> side(m.triangles.size());
    for (int i = 0; i < int(split.size()); ++i)
    {
        int j = t.twin[i];
        if (j <= i || !split[i] || side[i / 3].side >= 0 || side[j / 3].side >= 0 ||
            m.triangles[i / 3].matId != m.triangles[j / 3].matId || t.Source(i) != t.Source(t.Next(j)) ||
            t.Source(j) != t.Source(t.Next(i)))
            continue;
        auto u = split[t.Next(i)] ? t.Next(i) : t.Prev(i);
        auto v = split[t.Next(i)] ? t.Next(j) : t.Prev(j);
        if (!split[u] || !split[v] || split[t.Next(i)] == split[t.Prev(i)] || split[t.Next(j)] == split[t.Prev(j)])
            continue;
        unsigned a = t.Source(u), b = t.Source(t.Next(u)), c = t.Source(v), d = t.Source(t.Next(v));
        auto longSide = m.positions[b] - m.positions[a], shortSide = m.positions[d] - m.positions[a];
        if (longSide.LengthSQ() <= shortSide.LengthSQ() ||
            std::abs(longSide.Dot(shortSide)) > 1e-5f * longSide.Length() * shortSide.Length() ||
            (longSide + (m.positions[d] - m.positions[c])).LengthSQ() >
                (std::min)(1e-10f * shortSide.LengthSQ(), 1e-12f * longSide.LengthSQ()))
            continue;
        if (!m.uvs.empty())
        {
            auto delta = (m.uvs[b] - m.uvs[a]) + (m.uvs[d] - m.uvs[c]);
            if (std::abs(delta.x) > 1e-6f || std::abs(delta.y) > 1e-6f)
                continue;
        }
        if (!m.normals.empty() && ((m.normals[b] - m.normals[a]) + (m.normals[d] - m.normals[c])).LengthSQ() > 1e-12f)
            continue;
        if (!m.masks.empty())
        {
            bool affine = true;
            for (unsigned k = 0; k < MaskCount; ++k)
                if (std::abs(m.masks[b][k] - m.masks[a][k] + m.masks[d][k] - m.masks[c][k]) > 1e-6f)
                    affine = false;
            if (!affine)
                continue;
        }
        side[i / 3] = {u, v};
        side[j / 3] = {v, u};
        split[i] = split[j] = false;
    }
    return side;
}

unsigned Midpoint(RawTriangleMesh& m, unsigned a, unsigned b)
{
    unsigned id = unsigned(m.positions.size());
    m.positions.push_back((m.positions[a] + m.positions[b]) * .5f);
    if (!m.uvs.empty())
        m.uvs.push_back((m.uvs[a] + m.uvs[b]) * .5f);
    if (!m.normals.empty())
    {
        auto n = m.normals[a] + m.normals[b];
        if (n.LengthSQ() > 1e-12f)
            n.Normalize();
        m.normals.push_back(n);
    }
    if (!m.masks.empty())
    {
        VertexMasks mask{};
        for (unsigned j = 0; j < MaskCount; ++j)
            mask[j] = (m.masks[a][j] + m.masks[b][j]) * .5f;
        m.masks.push_back(mask);
    }
    return id;
}

// Rotate the triangle cyclically to put the unique split (or unsplit) edge first.
void Emit(const Top& t, int base, const std::vector<unsigned>& mid, std::vector<RawTriangleMesh::Tri>& faces)
{
    auto& tri = t.mesh.triangles[base / 3];
    int count = 0;
    for (int j = base; j < base + 3; ++j)
        count += mid[j] != Unsplit;
    if (!count)
    {
        faces.push_back(tri);
        return;
    }
    auto add = [&](unsigned a, unsigned b, unsigned c) { faces.push_back({{a, b, c}, tri.matId}); };
    int i = base;
    if (count == 1)
        while (mid[i] == Unsplit)
            ++i;
    if (count == 2)
        while (mid[i] != Unsplit)
            ++i;
    int j = Top::Next(i), k = Top::Prev(i);
    unsigned a = t.Source(i), b = t.Source(j), c = t.Source(k), ab = mid[i], bc = mid[j], ca = mid[k];
    if (count == 1)
    {
        add(a, ab, c);
        add(ab, b, c);
    }
    else if (count == 2)
    {
        add(c, ca, bc);
        auto& v = t.mesh.positions;
        if ((v[a] - v[bc]).LengthSQ() <= (v[b] - v[ca]).LengthSQ())
        {
            add(a, b, bc);
            add(a, bc, ca);
        }
        else
        {
            add(a, b, ca);
            add(b, bc, ca);
        }
    }
    else
    {
        add(a, ab, ca);
        add(b, bc, ab);
        add(c, ca, bc);
        add(ab, bc, ca);
    }
}
} // namespace

bool RefineMesh(const RawTriangleMesh& source, const RefineOptions& p, const MeshEvalBudget& budget,
                RawTriangleMesh& result, std::string& error)
{
    if (p.selection == Selection::Mask &&
        (p.channel >= MaskCount || !(source.processing.channels & (1u << p.channel)) ||
         source.masks.size() != source.positions.size()))
    {
        error = "missing refinement mask";
        return false;
    }
    if (!source.normals.empty() && source.normals.size() != source.positions.size())
    {
        error = "incomplete mesh normals";
        return false;
    }
    if (p.iterations < 1 || p.iterations > 6 || !(p.maxEdge >= 0))
    {
        error = "invalid refinement settings";
        return false;
    }
    RawTriangleMesh m = source;
    for (int pass = 0; pass < p.iterations; ++pass)
    {
        Top t(m);
        if (!t.Build(false, error))
            return false;
        auto split = Select(t, p);
        auto strips = PairStrips(t, split);
        size_t extraFaces = std::count(split.begin(), split.end(), true);
        if (!extraFaces)
            break;
        size_t vertices = m.positions.size();
        auto shared = [&](int c)
        {
            int d = t.twin[c];
            return d >= 0 && d < c && t.Source(c) == t.Source(Top::Next(d)) && t.Source(Top::Next(c)) == t.Source(d);
        };
        for (int c = 0; c < int(split.size()); ++c)
            if (split[c] && !shared(c))
                ++vertices;
        if (vertices > budget.maxVertices || m.triangles.size() + extraFaces > budget.maxTriangles)
        {
            error = "refinement exceeds mesh budget at iteration " + std::to_string(pass + 1);
            return false;
        }
        std::vector<unsigned> mid(split.size(), Unsplit);
        for (int c = 0; c < int(split.size()); ++c)
            if (split[c])
            {
                // Share topology across UV seams but interpolate each chart independently.
                mid[c] = shared(c) ? mid[t.twin[c]] : Midpoint(m, t.Source(c), t.Source(Top::Next(c)));
            }
        std::vector<RawTriangleMesh::Tri> faces;
        faces.reserve(m.triangles.size() + extraFaces);
        for (int c = 0; c < int(split.size()); c += 3)
        {
            auto [i, j] = strips[c / 3];
            if (i < 0)
            {
                Emit(t, c, mid, faces);
                continue;
            }
            if (i > j)
                continue;
            unsigned a = t.Source(i), b = t.Source(t.Next(i)), r = t.Source(j), d = t.Source(t.Next(j));
            auto slot = m.triangles[c / 3].matId;
            faces.push_back({{a, mid[i], mid[j]}, slot});
            faces.push_back({{a, mid[j], d}, slot});
            faces.push_back({{mid[i], b, r}, slot});
            faces.push_back({{mid[i], r, mid[j]}, slot});
        }
        // Finalization discards faces below this threshold. Reject the pass
        // before it can create a hole in an otherwise closed mesh.
        for (auto& tri : faces)
        {
            const auto& v = m.positions;
            auto [a, b, c] = tri.idx;
            if (!((v[b] - v[a]).Cross(v[c] - v[a]).Length() > 1e-10f))
            {
                error = "refinement would collapse a face at iteration " + std::to_string(pass + 1);
                return false;
            }
        }
        m.triangles.swap(faces);
    }
    // A rounded midpoint can coincide with an existing vertex at extreme scales.
    if (m.triangles.size() != source.triangles.size() && !Top(m).Build(false, error))
        return false;
    m.processing.refineInput = source.triangles.size();
    m.processing.refineOutput = m.triangles.size();
    result = std::move(m);
    return true;
}
} // namespace Aurora::MeshGen
