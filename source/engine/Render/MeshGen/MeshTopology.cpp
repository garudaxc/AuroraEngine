#include "MeshTopology.h"
#include <map>

namespace Aurora::MeshGen
{
std::string MeshTopology::Edge(int c) const
{
    return "edge " + std::to_string(Source(c)) + "-" + std::to_string(Source(Next(c)));
}
float MeshTopology::SignedAngle(int c) const
{
    auto a = normals[c / 3], b = normals[twin[c] / 3];
    return std::atan2(Vector3f::Dot(Vector3f::Cross(a, b), Direction(c)), Vector3f::Dot(a, b)) * kRadToDeg;
}
bool MeshTopology::IndexPositions(std::string& error)
{
    ids.clear();
    fans.clear();
    twin.clear();
    normals.clear();
    const size_t size = mesh.positions.size();
    if ((!mesh.uvs.empty() && mesh.uvs.size() != size) || (!mesh.masks.empty() && mesh.masks.size() != size))
    {
        error = "incomplete mesh attributes";
        return false;
    }
    std::map<std::array<float, 3>, int> vertices;
    for (auto& p : mesh.positions)
    {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
        {
            error = "non-finite mesh position";
            return false;
        }
        ids.push_back(vertices.emplace(std::array<float, 3>{p.x, p.y, p.z}, int(vertices.size())).first->second);
    }
    fans.resize(vertices.size());
    return true;
}
bool MeshTopology::Build(bool closed, std::string& error)
{
    if (!IndexPositions(error))
        return false;
    twin.resize(mesh.triangles.size() * 3, -1);
    std::unordered_map<uint64_t, int> edges;
    for (int c = 0; c < int(twin.size()); ++c)
    {
        if (Source(c) >= ids.size() || Source(Next(c)) >= ids.size() || Source(Prev(c)) >= ids.size())
        {
            error = "out of range " + Edge(c);
            return false;
        }
        if (c % 3 == 0)
        {
            auto n = Vector3f::Cross(Point(c + 1) - Point(c), Point(c + 2) - Point(c));
            float len = n.Length();
            if (!(len > 1e-12f) || !std::isfinite(len))
            {
                error = "degenerate triangle at " + Edge(c);
                return false;
            }
            normals.push_back(n * (1.f / len));
        }
        auto a = Id(c), b = Id(Next(c));
        fans[a].push_back(c);
        uint64_t key = (uint64_t((std::min)(a, b)) << 32) | unsigned((std::max)(a, b));
        auto [it, added] = edges.emplace(key, c);
        if (!added)
        {
            int other = it->second;
            if (twin[other] >= 0 || Id(other) == a)
            {
                error = "non-manifold or inconsistent winding at " + Edge(c);
                return false;
            }
            twin[c] = other;
            twin[other] = c;
        }
    }
    // Walk around each vertex, starting at the open end for a boundary fan.
    for (auto& fan : fans)
    {
        if (fan.empty())
            continue;
        int start = fan.front();
        for (int c : fan)
            if (twin[c] < 0)
            {
                if (closed)
                {
                    error = "expected closed surface at " + Edge(c);
                    return false;
                }
                start = c;
            }
        int c = start;
        size_t count = 0;
        do
        {
            fan[count++] = c;
            c = twin[Prev(c)];
        } while (c >= 0 && c != start && count < fan.size());
        if (count != fan.size() || (c >= 0 && c != start))
        {
            error = "disconnected faces at " + Edge(start);
            return false;
        }
    }
    return true;
}
} // namespace Aurora::MeshGen
