#include "MeshOptimize.h"
#include "MeshQuality.h"
#include "MeshTopology.h"
#include <set>

namespace Aurora::MeshGen
{
namespace
{
using V = Vector3f;
using Top = MeshTopology;

bool SameAttributes(const RawTriangleMesh& m, unsigned a, unsigned b)
{
    if (a == b)
        return true;
    return (m.uvs.empty() || (m.uvs[a].x == m.uvs[b].x && m.uvs[a].y == m.uvs[b].y)) &&
           (m.normals.empty() || (m.normals[a] - m.normals[b]).LengthSQ() == 0) &&
           (m.masks.empty() || m.masks[a] == m.masks[b]);
}

// Compare local minima, count below target and squared angular deficit, in degrees.
struct Score
{
    float worst = 180, deficit = 0;
    int thin = 0;
    void Add(V a, V b, V c, float target)
    {
        float angle = MinAngleDeg(a, b, c);
        worst = (std::min)(angle, worst);
        if (angle < target)
        {
            ++thin;
            deficit += (target - angle) * (target - angle);
        }
    }
    bool Improves(const Score& old) const
    {
        return worst >= old.worst && thin <= old.thin && deficit + 1e-5f < old.deficit;
    }
};
Score Measure(const RawTriangleMesh& m, float target)
{
    Score score;
    for (auto& tri : m.triangles)
    {
        auto [a, b, c] = tri.idx;
        score.Add(m.positions[a], m.positions[b], m.positions[c], target);
    }
    return score;
}

bool Oriented(V a, V b, V c, V normal) { return (b - a).Cross(c - a).Dot(normal) > 1e-10f; }

// Both diagonals must interpolate the same UVs, normals and masks where
// they cross. For a planar quad this preserves the entire affine chart.
bool ChartMatches(const RawTriangleMesh& m, unsigned a, unsigned b, unsigned c, unsigned d, V n)
{
    const auto& p = m.positions;
    V ab = p[b] - p[a], cd = p[d] - p[c], ac = p[c] - p[a];
    float den = ab.Cross(cd).Dot(n);
    if (std::abs(den) < 1e-10f)
        return false;
    float s = ac.Cross(cd).Dot(n) / den, t = ac.Cross(ab).Dot(n) / den;
    if (!(0 < s && s < 1 && 0 < t && t < 1))
        return false;
    auto match = [&](float x, float y, float z, float w)
    { return std::abs((x + (y - x) * s) - (z + (w - z) * t)) <= 1e-5f; };
    if (!m.uvs.empty())
        for (int i = 0; i < 2; ++i)
            if (!match(m.uvs[a][i], m.uvs[b][i], m.uvs[c][i], m.uvs[d][i]))
                return false;
    if (!m.normals.empty())
        for (int i = 0; i < 3; ++i)
            if (!match(m.normals[a][i], m.normals[b][i], m.normals[c][i], m.normals[d][i]))
                return false;
    if (!m.masks.empty())
        for (unsigned i = 0; i < MaskCount; ++i)
            if (!match(m.masks[a][i], m.masks[b][i], m.masks[c][i], m.masks[d][i]))
                return false;
    return true;
}

size_t Flip(RawTriangleMesh& m, const Top& t, float target)
{
    struct Candidate
    {
        int edge;
        float gain;
    };
    std::vector<Candidate> work;
    auto& pos = m.positions;
    for (int i = 0; i < int(t.twin.size()); ++i)
    {
        int j = t.twin[i];
        if (j < i || m.triangles[i / 3].matId != m.triangles[j / 3].matId)
            continue;
        unsigned a = t.Source(i), b = t.Source(Top::Next(i)), c = t.Source(Top::Prev(i)), d = t.Source(Top::Prev(j));
        if (!SameAttributes(m, a, t.Source(Top::Next(j))) || !SameAttributes(m, b, t.Source(j)))
            continue;
        V n = t.normals[i / 3];
        if (n.Dot(t.normals[j / 3]) < .999999f ||
            std::abs((pos[d] - pos[a]).Dot(n)) > 1e-6f * (pos[b] - pos[a]).Length())
            continue;
        Score old, next;
        old.Add(pos[a], pos[b], pos[c], target);
        old.Add(pos[b], pos[a], pos[d], target);
        if (!old.thin || !Oriented(pos[c], pos[d], pos[b], n) || !Oriented(pos[d], pos[c], pos[a], n))
            continue;
        next.Add(pos[c], pos[d], pos[b], target);
        next.Add(pos[d], pos[c], pos[a], target);
        if (!next.Improves(old) || !ChartMatches(m, a, b, c, d, n))
            continue;
        int u = t.ids[c], v = t.ids[d];
        if (t.fans[u].size() > t.fans[v].size())
            std::swap(u, v);
        if (std::any_of(t.fans[u].begin(), t.fans[u].end(),
                        [&](int e) { return t.Id(Top::Next(e)) == v || t.Id(Top::Prev(e)) == v; }))
            continue;
        work.push_back({i, old.deficit - next.deficit});
    }
    std::stable_sort(work.begin(), work.end(), [](auto a, auto b) { return a.gain > b.gain; });
    std::vector<bool> used(m.triangles.size());
    std::set<std::pair<int, int>> diagonals;
    for (auto item : work)
    {
        int i = item.edge, j = t.twin[i];
        if (used[i / 3] || used[j / 3])
            continue;
        auto a = t.Source(i), b = t.Source(Top::Next(i)), c = t.Source(Top::Prev(i)), d = t.Source(Top::Prev(j));
        if (!diagonals.emplace((std::min)(t.ids[c], t.ids[d]), (std::max)(t.ids[c], t.ids[d])).second)
            continue;
        used[i / 3] = used[j / 3] = true;
        m.triangles[i / 3].idx = {c, d, b};
        m.triangles[j / 3].idx = {d, c, a};
    }
    return diagonals.size();
}

bool Pinned(const Top& t, const std::vector<int>& fan, float cosCrease)
{
    int first = fan.front();
    for (int c : fan)
    {
        int d = t.twin[c];
        if (d < 0 || t.normals[c / 3].Dot(t.normals[d / 3]) <= cosCrease ||
            t.mesh.triangles[c / 3].matId != t.mesh.triangles[first / 3].matId ||
            !SameAttributes(t.mesh, t.Source(c), t.Source(first)) ||
            !SameAttributes(t.mesh, t.Source(Top::Next(c)), t.Source(d)))
            return true;
    }
    return false;
}

// Tangential relaxation with a bounded line search. Clamp from the original
// input every pass, never from the previous position.
bool Relax(RawTriangleMesh& m, const Top& t, const RawTriangleMesh& source, const RetriangulateOptions& p,
           const std::vector<bool>& pinned)
{
    bool changed = false;
    float cosCrease = std::cos(p.creaseDeg * kDegToRad);
    for (auto& fan : t.fans)
    {
        if (fan.empty() || pinned[t.Source(fan.front())] || Pinned(t, fan, cosCrease))
            continue;
        auto id = t.Source(fan.front());
        V old = m.positions[id], origin = source.positions[id], normal(0, 0, 0), sum(0, 0, 0);
        Score score;
        for (int c : fan)
        {
            V a = t.Point(Top::Next(c)), b = t.Point(Top::Prev(c));
            score.Add(old, a, b, p.minAngleDeg);
            sum += a - old;
            normal += (a - old).Cross(b - old);
        }
        if (!score.thin || normal.LengthSQ() < 1e-20f)
            continue;
        normal *= 1.f / normal.Length();
        V step = (sum - normal * normal.Dot(sum)) / float(fan.size());
        V delta = old - origin + step;
        if (delta.Length() > p.maxDisplacement)
            delta *= p.maxDisplacement / delta.Length();
        step = origin + delta - old;
        V best = old;
        for (float scale : {1.f, .5f, .25f, .125f})
        {
            V candidate = old + step * scale;
            if ((candidate - origin).Length() > p.maxDisplacement)
                continue;
            Score test;
            bool valid = true;
            for (int c : fan)
            {
                V a = t.Point(Top::Next(c)), b = t.Point(Top::Prev(c));
                if (!Oriented(candidate, a, b, t.normals[c / 3]))
                {
                    valid = false;
                    break;
                }
                test.Add(candidate, a, b, p.minAngleDeg);
            }
            if (valid && test.Improves(score))
            {
                score = test;
                best = candidate;
            }
        }
        if ((best - old).LengthSQ() == 0)
            continue;
        for (auto c : fan)
            m.positions[t.Source(c)] = best;
        changed = true;
    }
    return changed;
}

// Flipping across matching split corners can leave unused raw indices.
void Compact(RawTriangleMesh& m)
{
    std::vector<unsigned> remap(m.positions.size(), ~0u);
    for (auto& tri : m.triangles)
        for (auto v : tri.idx)
            remap[v] = 0;
    unsigned count = 0;
    for (size_t i = 0; i < remap.size(); ++i)
        if (remap[i] != ~0u)
        {
            remap[i] = count;
            m.positions[count] = m.positions[i];
            if (!m.normals.empty())
                m.normals[count] = m.normals[i];
            if (!m.uvs.empty())
                m.uvs[count] = m.uvs[i];
            if (!m.masks.empty())
                m.masks[count] = m.masks[i];
            ++count;
        }
    m.positions.resize(count);
    if (!m.normals.empty())
        m.normals.resize(count);
    if (!m.uvs.empty())
        m.uvs.resize(count);
    if (!m.masks.empty())
        m.masks.resize(count);
    for (auto& tri : m.triangles)
        for (auto& v : tri.idx)
            v = remap[v];
}
} // namespace

bool RetriangulateMesh(RawTriangleMesh& mesh, const RetriangulateOptions& p, std::string& error)
{
    if (!(p.iterations >= 1 && p.iterations <= 12 && p.minAngleDeg > 0 && p.minAngleDeg <= 60 &&
          p.maxDisplacement >= 0 && std::isfinite(p.maxDisplacement) && p.creaseDeg >= 1 && p.creaseDeg <= 180) ||
        (!mesh.normals.empty() && mesh.normals.size() != mesh.positions.size()))
    {
        error = "invalid retriangulation settings or attributes";
        return false;
    }
    RawTriangleMesh m = mesh;
    Top t(m);
    if (!t.Build(false, error))
        return false;
    auto& stats = m.processing;
    auto start = Measure(m, p.minAngleDeg);
    stats.retriangulated = m.triangles.size();
    stats.thinBefore = start.thin;
    stats.minAngleBefore = start.worst;
    stats.movedVertices = stats.edgeFlips = 0;
    stats.maxDisplacement = 0;
    std::vector<bool> pinned(m.positions.size());
    if (p.maxDisplacement > 0)
    {
        float cosCrease = std::cos(p.creaseDeg * kDegToRad);
        for (auto& fan : t.fans)
            if (!fan.empty() && Pinned(t, fan, cosCrease))
                for (int c : fan)
                    pinned[t.Source(c)] = true;
    }
    for (int iter = 0; iter < p.iterations && start.thin; ++iter)
    {
        size_t flips = Flip(m, t, p.minAngleDeg);
        stats.edgeFlips += flips;
        if (flips && !t.Build(false, error))
            return false;
        bool moved = p.maxDisplacement > 0 && Relax(m, t, mesh, p, pinned);
        if (!moved && !flips)
            break;
        if (moved && !t.Build(false, error))
            return false;
    }
    for (auto& fan : t.fans)
        if (!fan.empty())
        {
            unsigned v = t.Source(fan.front());
            float dist = (m.positions[v] - mesh.positions[v]).Length();
            if (dist > 0)
                ++stats.movedVertices;
            stats.maxDisplacement = (std::max)(stats.maxDisplacement, dist);
        }
    auto end = Measure(m, p.minAngleDeg);
    stats.thinAfter = end.thin;
    stats.minAngleAfter = end.worst;
    if (stats.edgeFlips)
        Compact(m);
    mesh = std::move(m);
    return true;
}
} // namespace Aurora::MeshGen
