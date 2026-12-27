#pragma once
#include "MeshGenTypes.h"

namespace Aurora::MeshGen
{
// All three corners have the same cross-product magnitude; the largest
// dot product corresponds to the smallest interior angle.
inline float MinAngleDeg(const Vector3f& a, const Vector3f& b, const Vector3f& c)
{
    auto ab = b - a, ac = c - a, bc = c - b;
    return std::atan2(ab.Cross(ac).Length(), (std::max)({ab.Dot(ac), -ab.Dot(bc), ac.Dot(bc)})) * kRadToDeg;
}

struct QualityOptions
{
    bool requireClosed = false, intersections = false;
    float minAngleDeg = 5, maxEdge = 0;
    size_t pairBudget = 4000000;
};

enum class MeshIssue : unsigned
{
    InvalidIndex,
    Degenerate,
    Duplicate,
    Winding,
    NonManifoldEdge,
    DisconnectedFan,
    Intersection,
    Boundary,
    Unused,
    Thin,
    LongEdge,
    InvalidUV,
    CollapsedUV,
    Count
};
constexpr size_t IssueCount = static_cast<size_t>(MeshIssue::Count);
inline constexpr const char* IssueNames[IssueCount] = {
    "invalid_indices",   "degenerate_faces", "duplicate_faces",   "inconsistent_edges", "non_manifold_edges",
    "disconnected_fans", "intersections",    "boundary_edges",    "unused_vertices",    "thin_faces",
    "long_edges",        "invalid_uv_faces", "collapsed_uv_faces"};
struct QualityLocation
{
    int corner = -1, otherFace = -1, vertex = -1;
};
struct MeshQuality
{
    std::array<size_t, IssueCount> counts{};
    std::array<std::vector<QualityLocation>, IssueCount> locations;
    std::vector<unsigned> faceIssues;
    size_t weldedVertices = 0, edges = 0, uvSeams = 0, materialEdges = 0, pairs = 0;
    double area = 0, signedVolume = 0;
    float longestEdge = 0, minAngleDeg = 180;
    bool topologyValid = false, closed = false, passed = false, complete = true;
    size_t Count(MeshIssue issue) const { return counts[static_cast<unsigned>(issue)]; }
    void Record(MeshIssue kind, int corner, int otherFace = -1, int vertex = -1);
};
bool DiagnoseMesh(const RawTriangleMesh& mesh, const QualityOptions& options, MeshQuality& report, std::string& error);
} // namespace Aurora::MeshGen
