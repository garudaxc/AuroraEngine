#include "MeshTopology.h"
#include "MeshOptimize.h"
#include "MeshQuality.h"
#include <set>
#include <meshoptimizer.h>
#include <map>

namespace Aurora::MeshGen
{
namespace
{
// Weld identical corners (UV projections can emit triangle soup), while
// keeping attribute discontinuities as paired seams for meshoptimizer.
struct Vertex
{
    std::array<float, 3> position;
    std::array<float, 5 + MaskCount> attributes;
    bool operator<(const Vertex& b) const
    {
        return position == b.position ? attributes < b.attributes : position < b.position;
    }
};
using Face = std::array<unsigned, 3>;

Face Key(unsigned a, unsigned b, unsigned c)
{
    Face face = {a, b, c};
    // Cyclic rotations are the same face. Reversed winding is not.
    auto start = std::min_element(face.begin(), face.end());
    std::rotate(face.begin(), start, face.end());
    return face;
}

bool BadShape(const RawTriangleMesh& m, const SimplifyOptions& p, unsigned i, unsigned j, unsigned k)
{
    auto a = m.positions[i], b = m.positions[j], c = m.positions[k];
    if (!((b - a).Cross(c - a).Length() > 1e-10f))
        return true;
    if (p.maxEdge > 0 &&
        (std::max)({(a - b).LengthSQ(), (b - c).LengthSQ(), (a - c).LengthSQ()}) > p.maxEdge * p.maxEdge)
        return true;
    return MinAngleDeg(a, b, c) < p.minAngleDeg;
}

// meshoptimizer picks the collapses. If a collapse creates a bad face,
// preserve its source neighbourhood and retry from the original slot.
// A pre-existing thin or long triangle may survive only unchanged.
size_t ReduceSlot(const RawTriangleMesh& m, const SimplifyOptions& p, const std::vector<Vertex>& vertices,
                  const std::vector<unsigned>& original, const std::vector<unsigned>& group,
                  std::vector<unsigned>& result, MeshProcessingStats& stats)
{
    constexpr float weights[] = {.25f, .25f, .25f, .1f, .1f, .25f, .25f, .25f, .25f};
    static_assert(sizeof(weights) / sizeof(float) == 5 + MaskCount);
    const size_t goal = (std::max)(size_t(1), size_t(double(group.size() / 3) * p.ratio));
    stats.simplifyTarget += goal;
    std::set<Face> inherited;
    auto bad = [&](unsigned a, unsigned b, unsigned c)
    { return BadShape(m, p, original[a], original[b], original[c]); };
    for (size_t k = 0; k < group.size(); k += 3)
    {
        auto a = group[k], b = group[k + 1], c = group[k + 2];
        if (bad(a, b, c))
            inherited.insert(Key(a, b, c));
    }

    std::vector<unsigned char> locks(vertices.size());
    std::vector<bool> affected(vertices.size()), survived(vertices.size());
    std::set<std::pair<unsigned, unsigned>> edges;
    constexpr int attempts = 8, localPasses = 3;
    size_t target = goal;
    for (int pass = 0; pass < attempts; ++pass)
    {
        float actual = 0;
        size_t count = meshopt_simplifyWithAttributes(
            result.data(), group.data(), group.size(), vertices.front().position.data(), vertices.size(),
            sizeof(Vertex), vertices.front().attributes.data(), sizeof(Vertex), weights, 5 + MaskCount, locks.data(),
            target * 3, p.targetError, meshopt_SimplifyLockBorder | meshopt_SimplifyRegularizeLight, &actual);
        if (!count || !(actual <= p.targetError))
            break;
        std::fill(affected.begin(), affected.end(), false);
        std::fill(survived.begin(), survived.end(), false);
        edges.clear();
        bool accepted = true;
        for (size_t i = 0; i < count; i += 3)
        {
            unsigned a = result[i], b = result[i + 1], c = result[i + 2];
            survived[a] = survived[b] = survived[c] = true;
            if (!bad(a, b, c) || inherited.count(Key(a, b, c)))
                continue;
            accepted = false;
            affected[a] = affected[b] = affected[c] = true;
            if (pass < localPasses)
            {
                edges.emplace(a, b);
                edges.emplace(b, c);
                edges.emplace(c, a);
            }
        }
        if (accepted)
        {
            if (count == group.size())
                ++stats.retainedSlots;
            stats.simplifyError = (std::max)(stats.simplifyError, actual);
            return count;
        }
        if (pass + 1 == attempts)
            break;
        bool changed = false;
        for (size_t i = 0; i < group.size(); i += 3)
        {
            // A surviving oriented edge identifies the original face on
            // the damaged side. Restore its lost opposite vertex first.
            for (unsigned j = 0; j < 3; ++j)
            {
                unsigned v = group[i + j], a = group[i + (j + 1) % 3], b = group[i + (j + 2) % 3];
                if (locks[v] || survived[v] || !(affected[a] || affected[b]))
                    continue;
                if (pass >= localPasses || edges.count({a, b}))
                {
                    locks[v] = meshopt_SimplifyVertex_Lock;
                    changed = true;
                }
            }
        }
        // If a conflict propagates, back off the requested reduction.
        // Keep all locks and always solve against the original vertices.
        if (!changed || pass >= 1)
        {
            const size_t base = (std::max)(target, count / 3);
            target = base + (group.size() / 3 - base + 3) / 4;
        }
        ++stats.qualityRetries;
    }
    ++stats.retainedSlots;
    result = group;
    return group.size();
}
} // namespace

bool SimplifyMesh(RawTriangleMesh& mesh, const SimplifyOptions& p, std::string& error)
{
    if (!(p.ratio > 0 && p.ratio <= 1 && p.targetError >= 0 && p.targetError <= 1 && p.minAngleDeg >= 0 &&
          p.minAngleDeg <= 60 && p.maxEdge >= 0 && std::isfinite(p.maxEdge)))
    {
        error = "invalid simplification settings";
        return false;
    }
    auto size = mesh.positions.size();
    if ((!mesh.normals.empty() && mesh.normals.size() != size) || (!mesh.uvs.empty() && mesh.uvs.size() != size) ||
        (!mesh.masks.empty() && mesh.masks.size() != size))
    {
        error = "invalid simplification vertex attributes";
        return false;
    }
    RawTriangleMesh out;
    out.materials = mesh.materials;
    out.processing = mesh.processing;
    out.processing.simplifyInput = mesh.triangles.size();
    out.processing.simplifyError = 0;
    out.processing.simplifyTarget = out.processing.qualityRetries = out.processing.retainedSlots = 0;
    std::map<uint16_t, std::vector<unsigned>> groups;
    for (auto& tri : mesh.triangles)
    {
        auto& group = groups[tri.matId];
        group.insert(group.end(), tri.idx.begin(), tri.idx.end());
    }
    for (auto& [slot, group] : groups)
    {
        std::vector<Vertex> vertices;
        std::map<Vertex, unsigned> unique;
        std::vector<unsigned> original;
        for (auto& i : group)
        {
            if (i >= size)
            {
                error = "invalid simplification index";
                return false;
            }
            auto position = mesh.positions[i], n = mesh.normals.empty() ? Vector3f(0, 0, 0) : mesh.normals[i];
            auto uv = mesh.uvs.empty() ? Vector2f(0, 0) : mesh.uvs[i];
            Vertex key{{position.x, position.y, position.z}, {n.x, n.y, n.z, uv.x, uv.y}};
            if (!mesh.masks.empty())
                std::copy(mesh.masks[i].begin(), mesh.masks[i].end(), key.attributes.begin() + 5);
            const auto finite = [](float v) { return std::isfinite(v); };
            if (!std::all_of(key.position.begin(), key.position.end(), finite) ||
                !std::all_of(key.attributes.begin(), key.attributes.end(), finite))
            {
                error = "non-finite simplification input";
                return false;
            }
            auto [it, added] = unique.emplace(key, unsigned(vertices.size()));
            if (added)
            {
                original.push_back(i);
                vertices.push_back(key);
            }
            i = it->second;
        }
        // Each slot is simplified separately. Locking open borders thus
        // also prevents cracks between independently reduced materials.
        std::vector<unsigned> result(group.size());
        const auto count = ReduceSlot(mesh, p, vertices, original, group, result, out.processing);
        std::vector<unsigned> remap(vertices.size(), ~0u);
        for (size_t k = 0; k < count; k += 3)
        {
            RawTriangleMesh::Tri tri;
            tri.matId = slot;
            for (int j = 0; j < 3; ++j)
            {
                auto v = result[k + j], id = original[v];
                if (remap[v] == ~0u)
                {
                    remap[v] = unsigned(out.positions.size());
                    out.positions.push_back(mesh.positions[id]);
                    if (!mesh.normals.empty())
                        out.normals.push_back(mesh.normals[id]);
                    if (!mesh.uvs.empty())
                        out.uvs.push_back(mesh.uvs[id]);
                    if (!mesh.masks.empty())
                        out.masks.push_back(mesh.masks[id]);
                }
                tri.idx[j] = remap[v];
            }
            out.triangles.push_back(tri);
        }
    }
    out.processing.simplifyOutput = out.triangles.size();
    // Meshoptimizer operates on separate material charts. Guard their
    // assembled topology as well, including an accidental disconnected fan.
    if (out.triangles.size() < mesh.triangles.size())
    {
        std::string reason;
        MeshTopology reduced(out);
        auto open = [](const MeshTopology& t) { return std::find(t.twin.begin(), t.twin.end(), -1) != t.twin.end(); };
        const bool valid = reduced.Build(false, reason);
        if (!valid || open(reduced))
        {
            MeshTopology input(mesh);
            if (input.Build(false, reason) && (!valid || !open(input)))
            {
                mesh.processing = out.processing;
                mesh.processing.simplifyOutput = mesh.triangles.size();
                mesh.processing.retainedSlots = groups.size();
                mesh.processing.simplifyError = 0;
                return true;
            }
        }
    }
    mesh = std::move(out);
    return true;
}
} // namespace Aurora::MeshGen
