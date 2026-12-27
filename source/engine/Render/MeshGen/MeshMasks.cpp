#include "MeshTopology.h"
#include "TriangleTree.h"

namespace Aurora::MeshGen
{
bool CurvatureMask(RawTriangleMesh& mesh, float angleDeg, std::string& error)
{
    MeshTopology t(mesh);
    if (!t.Build(false, error))
        return false;
    std::vector<VertexMasks> weights(t.fans.size());
    for (int c = 0; c < int(t.twin.size()); ++c)
    {
        int d = t.twin[c];
        if (d < c)
            continue;
        float angle = t.SignedAngle(c);
        unsigned channel = angle < 0 ? ConcaveMask : ConvexMask;
        for (int i : {t.Id(c), t.Id(d)})
            weights[i][channel] = (std::max)(weights[i][channel], (std::min)(1.f, std::abs(angle) / angleDeg));
    }
    mesh.masks.resize(mesh.positions.size());
    for (size_t i = 0; i < t.ids.size(); ++i)
        for (auto channel : {ConvexMask, ConcaveMask})
            mesh.masks[i][channel] = weights[t.ids[i]][channel];
    mesh.processing.channels |= (1u << ConvexMask) | (1u << ConcaveMask);
    return true;
}

using V = Vector3f;
bool OcclusionMaskBake(RawTriangleMesh& mesh, float radius, int samples, std::string& error)
{
    MeshTopology t(mesh);
    if (!t.Build(false, error))
        return false;
    if (t.fans.size() * samples > 4000000)
    {
        error = "occlusion ray budget exceeded";
        return false;
    }
    TriangleTree tree(t);
    std::vector<float> values(t.fans.size());
    std::vector<V> directions;
    for (int i = 0; i < samples; ++i)
    {
        float z = (i + 0.5f) / samples, theta = i * 2.39996323f;
        directions.emplace_back(std::sqrt(z) * std::cos(theta), std::sqrt(z) * std::sin(theta), std::sqrt(1 - z));
    }
    for (auto& fan : t.fans)
    {
        if (fan.empty())
            continue;
        V normal = V::ZERO;
        for (int c : fan)
        {
            float cosine = t.Direction(c).Dot(-t.Direction(t.Prev(c)));
            normal += t.normals[c / 3] * std::acos(std::clamp(cosine, -1.f, 1.f));
        }
        if (normal.LengthSQ() < 1e-10f)
            normal = t.normals[fan.front() / 3];
        normal.Normalize();
        V u = normal.Cross(std::abs(normal.z) < 0.9f ? V::UNIT_Z : V::UNIT_X);
        u.Normalize();
        V v = normal.Cross(u);
        float bias = (std::max)(radius * 1e-5f, 1e-7f);
        V origin = t.Point(fan.front()) + normal * bias;
        int hits = 0;
        for (auto d : directions)
            if (tree.Hit(0, origin, u * d.x + v * d.y + normal * d.z, radius, bias))
                ++hits;
        values[t.Id(fan.front())] = float(hits) / samples;
    }
    mesh.masks.resize(mesh.positions.size());
    for (size_t i = 0; i < t.ids.size(); ++i)
        mesh.masks[i][OcclusionMask] = values[t.ids[i]];
    mesh.processing.channels |= 1u << OcclusionMask;
    return true;
}
} // namespace Aurora::MeshGen
