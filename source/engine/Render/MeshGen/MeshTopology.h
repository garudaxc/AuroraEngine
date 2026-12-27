#pragma once
#include "MeshGenTypes.h"

namespace Aurora::MeshGen
{
struct BevelOptions
{
    float width = 0, angleDeg = 30;
    int segments = 1;
    bool clampWidth = false;
    std::string selection = "both", slot;
};
bool BevelEdges(RawTriangleMesh&, const BevelOptions&, const MeshEvalBudget&, std::string&);
bool CurvatureMask(RawTriangleMesh&, float angleDeg, std::string&);
bool OcclusionMaskBake(RawTriangleMesh&, float radius, int samples, std::string&);

// Each corner is also the directed edge to the next corner in a triangle.
// Topological adjacency ignores shading splits. Source indices keep all attributes.
struct MeshTopology
{
    const RawTriangleMesh& mesh;
    explicit MeshTopology(const RawTriangleMesh& m) : mesh(m) {}
    std::vector<int> ids, twin;
    std::vector<std::vector<int>> fans;
    std::vector<Vector3f> normals;
    static int Next(int c) { return c % 3 == 2 ? c - 2 : c + 1; }
    static int Prev(int c) { return c % 3 == 0 ? c + 2 : c - 1; }
    unsigned Source(int c) const { return mesh.triangles[c / 3].idx[c % 3]; }
    int Id(int c) const { return ids[Source(c)]; }
    Vector3f Point(int c) const { return mesh.positions[Source(c)]; }
    Vector3f Direction(int c) const
    {
        auto d = Point(Next(c)) - Point(c);
        return d * (1.f / d.Length());
    }
    std::string Edge(int c) const;
    float SignedAngle(int c) const;
    // Index geometric positions independently of UV and normal splits.
    bool IndexPositions(std::string& error);
    bool Build(bool closed, std::string& error);
};
} // namespace Aurora::MeshGen
