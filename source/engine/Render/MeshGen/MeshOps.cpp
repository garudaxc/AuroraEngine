#include "Render/MeshGen/MeshOps.h"
#include "Core/DeterministicRandom.h"
#include "Render/MeshGen/SdfNoise.h"
#include "Scene/TangentSpace.h"
#include "Scene/Transform.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <unordered_map>

namespace Aurora::MeshGen
{
namespace
{

inline Vector3f NormalizeSafe(const Vector3f& v, const Vector3f& fallback = Vector3f::UNIT_Z)
{
    const float lenSq = v.LengthSQ();
    if (lenSq > 1e-12f && std::isfinite(lenSq))
        return v * (1.0f / std::sqrt(lenSq));
    return fallback;
}

inline Vector3f OrthogonalFallback(const Vector3f& n)
{
    const Vector3f ref = std::fabs(n.z) < 0.9f ? Vector3f::UNIT_Z : Vector3f::UNIT_X;
    return NormalizeSafe(Vector3f::Cross(ref, n), Vector3f::UNIT_X);
}

inline bool IsFiniteVec3(const Vector3f& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

AABB ComputePositionsBounds(const std::vector<Vector3f>& pos)
{
    AABB b;
    for (const auto& p : pos)
        if (IsFiniteVec3(p))
            b.Merge(p);
    return b;
}

void AppendTransformed(RawTriangleMesh& dst, const RawTriangleMesh& src, const Transform& xf, bool flipIfNegative)
{
    std::vector<std::uint16_t> matRemap(src.materials.Size(), 0);
    for (std::uint16_t i = 0; i < static_cast<std::uint16_t>(src.materials.Size()); ++i)
        matRemap[i] = dst.materials.Intern(src.materials.NameOf(i));

    const Matrix4f m = xf.GetMatrix();
    const Matrix4f nm = xf.GetNormalMatrix();
    const Vector3f sc = xf.GetScale();
    const bool flip = flipIfNegative && (sc.x * sc.y * sc.z < 0.0f);

    const auto base = static_cast<std::uint32_t>(dst.positions.size());
    const bool hasNormals = src.normals.size() == src.positions.size();
    const bool hasUvs = src.uvs.size() == src.positions.size();

    dst.processing.Merge(src.processing);
    if (!src.masks.empty() || !dst.masks.empty())
    {
        dst.masks.resize(base);
        if (src.masks.size() == src.positions.size())
            dst.masks.insert(dst.masks.end(), src.masks.begin(), src.masks.end());
        else
            dst.masks.resize(base + src.positions.size());
    }

    dst.positions.reserve(dst.positions.size() + src.positions.size());
    dst.normals.reserve(dst.normals.size() + src.positions.size());
    dst.uvs.reserve(dst.uvs.size() + src.positions.size());
    for (std::size_t i = 0; i < src.positions.size(); ++i)
    {
        const Vector3f& p = src.positions[i];
        dst.positions.push_back(Vector3f(
            p.x * m._11 + p.y * m._21 + p.z * m._31 + m._41,
            p.x * m._12 + p.y * m._22 + p.z * m._32 + m._42,
            p.x * m._13 + p.y * m._23 + p.z * m._33 + m._43));
        if (hasNormals)
        {
            const Vector3f& n = src.normals[i];
            if (n.LengthSQ() > 1e-10f)
            {
                dst.normals.push_back(NormalizeSafe(Vector3f(
                    n.x * nm._11 + n.y * nm._21 + n.z * nm._31,
                    n.x * nm._12 + n.y * nm._22 + n.z * nm._32,
                    n.x * nm._13 + n.y * nm._23 + n.z * nm._33)));
            }
            else
            {
                dst.normals.push_back(Vector3f::ZERO);
            }
        }
        else
        {
            dst.normals.push_back(Vector3f::ZERO);
        }
        dst.uvs.push_back(hasUvs ? src.uvs[i] : Vector2f::ZERO);
    }

    dst.triangles.reserve(dst.triangles.size() + src.triangles.size());
    for (const auto& t : src.triangles)
    {
        const std::uint16_t mappedMat = t.matId < matRemap.size() ? matRemap[t.matId] : 0;
        if (flip)
            dst.triangles.push_back({{base + t.idx[0], base + t.idx[2], base + t.idx[1]}, mappedMat});
        else
            dst.triangles.push_back({{base + t.idx[0], base + t.idx[1], base + t.idx[2]}, mappedMat});
    }
}

Vector3f ComputeTriNormal(const RawTriangleMesh& mesh, const RawTriangleMesh::Tri& t)
{
    const Vector3f& p0 = mesh.positions[t.idx[0]];
    const Vector3f& p1 = mesh.positions[t.idx[1]];
    const Vector3f& p2 = mesh.positions[t.idx[2]];
    return Vector3f::Cross(p1 - p0, p2 - p0);
}

int DominantAxis(const Vector3f& n)
{
    const float ax = std::fabs(n.x);
    const float ay = std::fabs(n.y);
    const float az = std::fabs(n.z);
    if (az >= ax && az >= ay) return 2;
    return ax >= ay ? 0 : 1;
}

std::uint64_t QuantizePosKey(const Vector3f& p)
{
    const auto qx = static_cast<std::int64_t>(std::llround(static_cast<double>(p.x) * 10000.0));
    const auto qy = static_cast<std::int64_t>(std::llround(static_cast<double>(p.y) * 10000.0));
    const auto qz = static_cast<std::int64_t>(std::llround(static_cast<double>(p.z) * 10000.0));
    std::uint64_t h = 14695981039346656037ull;
    auto mix = [&](std::uint64_t v) { h ^= v; h *= 1099511628211ull; };
    mix(static_cast<std::uint64_t>(qx));
    mix(static_cast<std::uint64_t>(qy));
    mix(static_cast<std::uint64_t>(qz));
    return h;
}

struct ExactPosKey
{
    std::int32_t x, y, z;
    bool operator<(const ExactPosKey& o) const
    {
        if (x != o.x) return x < o.x;
        if (y != o.y) return y < o.y;
        return z < o.z;
    }
};

ExactPosKey MakeExactPosKey(const Vector3f& p)
{
    return {
        static_cast<std::int32_t>(std::llround(static_cast<double>(p.x) * 10000.0)),
        static_cast<std::int32_t>(std::llround(static_cast<double>(p.y) * 10000.0)),
        static_cast<std::int32_t>(std::llround(static_cast<double>(p.z) * 10000.0)),
    };
}

} // namespace

bool MergeRawMeshes(const std::vector<RawTriangleMesh>& inputs,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error)
{
    outMesh.Clear();
    Transform id;
    std::size_t totalVerts = 0;
    std::size_t totalTris = 0;
    for (const auto& m : inputs)
    {
        totalVerts += m.positions.size();
        totalTris += m.triangles.size();
        if (totalVerts > budget.maxVertices || totalTris > budget.maxTriangles)
        {
            error = "MergeRawMeshes: combined mesh exceeds vertex/triangle budget.";
            return false;
        }
        AppendTransformed(outMesh, m, id, false);
    }
    if (outMesh.triangles.empty())
    {
        error = "MergeRawMeshes: merged mesh has no triangles.";
        return false;
    }
    return true;
}

bool TransformRawMesh(RawTriangleMesh& mesh,
    const Vector3f& translate,
    const Vector3f& eulerDeg,
    const Vector3f& scale,
    PivotAlign pivot)
{
    if (mesh.positions.empty())
        return false;
    Transform xf;
    xf.SetScale(scale);
    xf.SetEulerDegrees(eulerDeg);
    xf.SetTranslation(translate);

    RawTriangleMesh copy;
    AppendTransformed(copy, mesh, xf, true);
    mesh = std::move(copy);

    if (pivot != PivotAlign::None)
    {
        const AABB b = ComputePositionsBounds(mesh.positions);
        if (IsValidAabb3(b))
        {
            const Vector3f center = (b.vMin + b.vMax) * 0.5f;
            Vector3f shift(-center.x, -center.y, 0.0f);
            if (pivot == PivotAlign::Center) shift.z = -center.z;
            else if (pivot == PivotAlign::Bottom) shift.z = -b.vMin.z;
            else if (pivot == PivotAlign::Top) shift.z = -b.vMax.z;
            for (auto& p : mesh.positions)
                p += shift;
        }
    }
    return true;
}

bool BuildMeshArray(const RawTriangleMesh& source,
    const MeshArrayParams& params,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error)
{
    outMesh.Clear();
    if (source.triangles.empty())
    {
        error = "BuildMeshArray: source mesh is empty.";
        return false;
    }
    std::vector<Transform> xfs;
    if (params.mode == MeshArrayMode::Linear)
    {
        if (params.count < 1 || params.count > budget.maxArrayCopies)
        {
            error = "BuildMeshArray: linear count out of budget.";
            return false;
        }
        xfs.reserve(params.count);
        for (std::uint32_t i = 0; i < params.count; ++i)
        {
            Transform xf;
            xf.SetTranslation(params.start + params.step * static_cast<float>(i));
            xfs.push_back(xf);
        }
    }
    else if (params.mode == MeshArrayMode::Grid)
    {
        const std::uint64_t total = static_cast<std::uint64_t>(params.columns) * params.rows;
        if (params.columns < 1 || params.rows < 1 || total > budget.maxArrayCopies)
        {
            error = "BuildMeshArray: grid count out of budget.";
            return false;
        }
        xfs.reserve(static_cast<std::size_t>(total));
        for (std::uint32_t r = 0; r < params.rows; ++r)
        {
            for (std::uint32_t c = 0; c < params.columns; ++c)
            {
                Transform xf;
                xf.SetTranslation(Vector3f(
                    params.start.x + static_cast<float>(c) * params.spacing.x,
                    params.start.y + static_cast<float>(r) * params.spacing.y,
                    params.start.z));
                xfs.push_back(xf);
            }
        }
    }
    else
    {
        if (params.count < 1 || params.count > budget.maxArrayCopies || params.radius < 0.0f)
        {
            error = "BuildMeshArray: radial parameters out of budget.";
            return false;
        }
        xfs.reserve(params.count);
        for (std::uint32_t i = 0; i < params.count; ++i)
        {
            const float angDeg = params.startAngleDeg + params.sweepDeg * (static_cast<float>(i) / static_cast<float>(params.count));
            const float rad = angDeg * kDegToRad;
            Transform xf;
            xf.SetTranslation(Vector3f(
                params.center.x + params.radius * std::cos(rad),
                params.center.y + params.radius * std::sin(rad),
                params.center.z));
            if (params.align)
                xf.SetEulerDegrees(Vector3f(0.0f, 0.0f, angDeg));
            xfs.push_back(xf);
        }
    }

    const std::uint64_t estVerts = static_cast<std::uint64_t>(xfs.size()) * source.positions.size();
    const std::uint64_t estTris = static_cast<std::uint64_t>(xfs.size()) * source.triangles.size();
    if (estVerts > budget.maxVertices || estTris > budget.maxTriangles)
    {
        error = "BuildMeshArray: arrayed mesh exceeds vertex/triangle budget.";
        return false;
    }
    for (const auto& xf : xfs)
        AppendTransformed(outMesh, source, xf, true);
    return true;
}

bool SampleMeshScatter(const RawTriangleMesh& target,
    const MeshScatterParams& params,
    const MeshEvalBudget& budget,
    std::vector<Transform>& outTransforms,
    MeshScatterStats& stats,
    std::string& error)
{
    outTransforms.clear();
    stats = {};
    stats.requested = stats.rejected = params.count;
    if (target.triangles.empty())
    {
        error = "BuildMeshScatter: target mesh is empty.";
        return false;
    }
    if (params.count < 1 || params.count > budget.maxArrayCopies ||
        params.count > ((std::numeric_limits<std::uint32_t>::max)() - 64u) / 32u)
    {
        error = "BuildMeshScatter: count out of budget.";
        return false;
    }

    const float minNz = std::cos(std::clamp(params.maxSlopeDeg, 0.0f, 180.0f) * kDegToRad);
    std::vector<float> cdf;
    std::vector<std::size_t> triIdx;
    std::vector<Vector3f> triNormals;
    cdf.reserve(target.triangles.size());
    triIdx.reserve(target.triangles.size());
    triNormals.reserve(target.triangles.size());
    float totalArea = 0.0f;
    for (std::size_t i = 0; i < target.triangles.size(); ++i)
    {
        for (const auto index : target.triangles[i].idx)
        {
            if (index >= target.positions.size())
            {
                error = "BuildMeshScatter: invalid target index.";
                return false;
            }
        }
        const Vector3f cross = ComputeTriNormal(target, target.triangles[i]);
        const float area = 0.5f * cross.Length();
        if (area <= 1e-8f || !std::isfinite(area))
            continue;
        const Vector3f nrm = cross * (0.5f / area);
        if (nrm.z < minNz - 1e-5f)
        {
            ++stats.slopeRejectedTriangles;
            continue;
        }
        totalArea += area;
        cdf.push_back(totalArea);
        triIdx.push_back(i);
        triNormals.push_back(nrm);
    }
    stats.eligibleTriangles = static_cast<std::uint32_t>(cdf.size());
    if (cdf.empty() || totalArea <= 1e-8f || !std::isfinite(totalArea))
    {
        error = "BuildMeshScatter: no eligible target triangles match slope filter.";
        return false;
    }

    DeterministicRng rng(params.seed, 0x5CA77E2ull);
    outTransforms.reserve(params.count);
    const float minDistSq = (std::max)(0.0f, params.minDistance) * (std::max)(0.0f, params.minDistance);
    const std::uint32_t maxAttempts = params.count * 32u + 64u;

    // Keep RNG consumption and exact 3D distance tests identical for both paths.
    // A grid avoids scanning all previously placed copies for dense instance sets.
    using Cell = std::array<int, 3>;
    struct CellHash
    {
        std::size_t operator()(const Cell& c) const noexcept
        {
            return (c[0] * 73856093u) ^ (c[1] * 19349663u) ^ (c[2] * 83492791u);
        }
    };
    std::unordered_multimap<Cell, std::size_t, CellHash> cells;
    auto coord = [&](float v) {
        const double index = std::floor(static_cast<double>(v) / params.minDistance);
        return static_cast<int>(std::clamp(index, -2.0e9, 2.0e9));
    };
    auto tooClose = [&](const Cell& c, const Vector3f& pos) {
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const auto range = cells.equal_range(Cell{c[0] + dx, c[1] + dy, c[2] + dz});
                    for (auto it = range.first; it != range.second; ++it)
                        if ((pos - outTransforms[it->second].GetTranslation()).LengthSQ() < minDistSq)
                            return true;
                }
        return false;
    };

    while (outTransforms.size() < params.count && stats.attempts < maxAttempts)
    {
        ++stats.attempts;
        const float r = rng.NextFloat01() * totalArea;
        const auto it = std::lower_bound(cdf.begin(), cdf.end(), r);
        const std::size_t slot = static_cast<std::size_t>(it == cdf.end() ? cdf.size() - 1 : (it - cdf.begin()));
        const auto& tri = target.triangles[triIdx[slot]];
        float u = rng.NextFloat01();
        float v = rng.NextFloat01();
        if (u + v > 1.0f) { u = 1.0f - u; v = 1.0f - v; }
        const float w = 1.0f - u - v;
        const Vector3f pos = target.positions[tri.idx[0]] * w +
            target.positions[tri.idx[1]] * u + target.positions[tri.idx[2]] * v +
            triNormals[slot] * params.offsetAlongNormal;

        if (!IsFiniteVec3(pos))
        {
            error = "BuildMeshScatter: placement is not finite.";
            outTransforms.clear();
            return false;
        }
        if (minDistSq > 0.0f)
        {
            const Cell cell{coord(pos.x), coord(pos.y), coord(pos.z)};
            if (tooClose(cell, pos))
            {
                ++stats.distanceRejected;
                continue;
            }
            cells.emplace(cell, outTransforms.size());
        }

        const float yawRad = rng.RangeFloat(params.yawRangeDeg.x, params.yawRangeDeg.y) * kDegToRad;
        const float s = (std::max)(1e-4f, rng.RangeFloat(params.scaleRange.x, params.scaleRange.y));
        Quaternionf rot = Quaternionf::IDENTITY;
        rot.RotationAxis(Vector3f::UNIT_Z, yawRad);
        if (params.alignNormal)
        {
            const Vector3f nrm = triNormals[slot];
            const float d = std::clamp(Vector3f::Dot(Vector3f::UNIT_Z, nrm), -1.0f, 1.0f);
            Quaternionf alignQ = Quaternionf::IDENTITY;
            if (d < -0.9999f)
            {
                alignQ.RotationAxis(Vector3f::UNIT_X, kPi);
            }
            else if (d < 0.9999f)
            {
                const Vector3f axis = NormalizeSafe(Vector3f::Cross(Vector3f::UNIT_Z, nrm), Vector3f::UNIT_X);
                alignQ.RotationAxis(axis, std::acos(d));
            }
            Quaternionf combined;
            QuaternionMultiply(combined, alignQ, rot);
            rot = combined;
        }
        Transform xf;
        xf.SetTranslation(pos);
        xf.SetRotation(rot);
        xf.SetScale(Vector3f(s, s, s));
        outTransforms.push_back(xf);
    }
    stats.placed = static_cast<std::uint32_t>(outTransforms.size());
    stats.rejected = stats.requested - stats.placed;
    return true;
}

bool BuildMeshScatter(const RawTriangleMesh& target,
    const RawTriangleMesh& instance,
    const MeshScatterParams& params,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error)
{
    outMesh.Clear();
    if (instance.triangles.empty())
    {
        error = "BuildMeshScatter: instance mesh is empty.";
        return false;
    }
    MeshScatterStats stats;
    std::vector<Transform> placements;
    if (!SampleMeshScatter(target, params, budget, placements, stats, error))
        return false;
    if (placements.empty() || instance.positions.empty())
    {
        error = "BuildMeshScatter: failed to place any instances.";
        return false;
    }
    // Check actual placements, since min_distance can leave the result under-filled.
    if (placements.size() > budget.maxVertices / instance.positions.size() ||
        placements.size() > budget.maxTriangles / instance.triangles.size())
    {
        error = "BuildMeshScatter: scattered mesh exceeds vertex/triangle budget.";
        return false;
    }
    const auto vertices = instance.positions.size() * placements.size();
    outMesh.positions.reserve(vertices);
    outMesh.normals.reserve(vertices);
    outMesh.uvs.reserve(vertices);
    outMesh.triangles.reserve(instance.triangles.size() * placements.size());
    for (const Transform& xf : placements)
        AppendTransformed(outMesh, instance, xf, false);
    return true;
}

bool DeformRawMesh(RawTriangleMesh& mesh, const DeformParams& p, std::string& error)
{
    if (mesh.positions.empty() || p.axis < 0 || p.axis > 2 ||
        !(0 <= p.range.x && p.range.x < p.range.y && p.range.y <= 1))
    {
        error = "Invalid deformation axis, mesh or range.";
        return false;
    }
    const auto bounds = ComputePositionsBounds(mesh.positions);
    const int a = p.axis, b = (a + 1) % 3, c = (a + 2) % 3;
    const float extent = bounds.vMax[a] - bounds.vMin[a];
    if (extent < 1e-6f)
    {
        error = "Deformation axis has zero length.";
        return false;
    }
    const float start = bounds.vMin[a] + p.range.x * extent;
    const float length = (p.range.y - p.range.x) * extent;
    const Vector3f basis[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const auto center = (bounds.vMin + bounds.vMax) * 0.5f;
    const bool mask = p.mode == DeformMode::Mask;
    if (mask)
    {
        mesh.masks.resize(mesh.positions.size());
        mesh.processing.channels |= 1u << AxisMask;
    }
    for (size_t i = 0; i < mesh.positions.size(); ++i)
    {
        auto& v = mesh.positions[i];
        const float h = v[a] - start;
        const float t = std::clamp(h / length, 0.f, 1.f);
        const float x = v[b] - center[b], y = v[c] - center[c];
        const float angle = p.strength * t * kDegToRad;
        if (mask)
        {
            mesh.masks[i][AxisMask] = t;
            continue;
        }
        if (h <= 0)
            continue;
        if (p.mode == DeformMode::Taper)
            v += (basis[b] * x + basis[c] * y) * (t * (p.strength - 1));
        else if (p.mode == DeformMode::Twist)
            v += basis[b] * (x * (std::cos(angle) - 1) - y * std::sin(angle)) +
                 basis[c] * (y * (std::cos(angle) - 1) + x * std::sin(angle));
        else if (p.mode == DeformMode::Bend && std::fabs(p.strength) > 1e-5f)
        {
            const float radius = length / (p.strength * kDegToRad);
            if (x / radius >= 1)
            {
                error = "Bend would invert the inner surface.";
                return false;
            }
            const float tail = (std::max)(0.f, h - length);
            const float oneMinusCos = 2 * std::sin(angle / 2) * std::sin(angle / 2);
            v += basis[b] * ((radius - x) * oneMinusCos + tail * std::sin(angle)) +
                 basis[a] * ((radius - x) * std::sin(angle) + tail * std::cos(angle) - h);
        }
        else if (p.mode == DeformMode::Noise && t < 1)
        {
            const auto q = v * p.frequency;
            if (!IsFiniteVec3(q) || q.Length() > 1e8f)
            {
                error = "Noise coordinates out of range.";
                return false;
            }
            v += basis[b] * (p.strength * 4 * t * (1 - t) * ValueNoise3D(q, p.seed));
        }
        if (!IsFiniteVec3(v))
        {
            error = "Non-finite deformation.";
            return false;
        }
    }
    if (!mask)
    {
        for (const auto& tri : mesh.triangles)
            if (ComputeTriNormal(mesh, tri).LengthSQ() <= 1e-20f)
            {
                error = "Deformation created a collapsed triangle.";
                return false;
            }
        mesh.normals.clear();
    }
    return true;
}

void SmoothRawMeshTaubin(RawTriangleMesh& mesh, int iterations, float lambda, float mu)
{
    const std::size_t vCount = mesh.positions.size();
    if (vCount < 3 || mesh.triangles.empty())
        return;

    // Group spatially coincident vertices (so hard-seam split meshes stay welded while smoothing).
    std::map<ExactPosKey, std::vector<std::uint32_t>> groups;
    std::vector<std::uint32_t> vertGroup(vCount, 0);
    std::vector<std::vector<std::uint32_t>> groupMembers;
    std::vector<Vector3f> gPos;
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(vCount); ++i)
        groups[MakeExactPosKey(mesh.positions[i])].push_back(i);
    groupMembers.reserve(groups.size());
    gPos.reserve(groups.size());
    for (auto& [_, members] : groups)
    {
        const auto gid = static_cast<std::uint32_t>(groupMembers.size());
        Vector3f avg = Vector3f::ZERO;
        for (const auto vi : members)
        {
            vertGroup[vi] = gid;
            avg += mesh.positions[vi];
        }
        gPos.push_back(avg * (1.0f / static_cast<float>(members.size())));
        groupMembers.push_back(std::move(members));
    }

    std::vector<std::vector<std::uint32_t>> adj(groupMembers.size());
    for (const auto& t : mesh.triangles)
    {
        const std::uint32_t g0 = vertGroup[t.idx[0]];
        const std::uint32_t g1 = vertGroup[t.idx[1]];
        const std::uint32_t g2 = vertGroup[t.idx[2]];
        if (g0 != g1) { adj[g0].push_back(g1); adj[g1].push_back(g0); }
        if (g1 != g2) { adj[g1].push_back(g2); adj[g2].push_back(g1); }
        if (g2 != g0) { adj[g2].push_back(g0); adj[g0].push_back(g2); }
    }
    for (auto& list : adj)
    {
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
    }

    const int iters = std::clamp(iterations, 1, 20);
    std::vector<Vector3f> next(gPos.size());
    auto step = [&](float factor) {
        for (std::size_t i = 0; i < gPos.size(); ++i)
        {
            if (adj[i].empty()) { next[i] = gPos[i]; continue; }
            Vector3f sum = Vector3f::ZERO;
            for (const auto nb : adj[i])
                sum += gPos[nb];
            const Vector3f avg = sum * (1.0f / static_cast<float>(adj[i].size()));
            next[i] = gPos[i] + (avg - gPos[i]) * factor;
        }
        gPos.swap(next);
    };

    for (int it = 0; it < iters; ++it)
    {
        step(lambda);
        step(mu);
    }
    for (std::size_t g = 0; g < groupMembers.size(); ++g)
        for (const auto vi : groupMembers[g])
            mesh.positions[vi] = gPos[g];
    // Clear stale normal hints so FinalizeMesh recomputes them from smoothed positions.
    mesh.normals.assign(vCount, Vector3f::ZERO);
}

void ApplyUvMapRaw(RawTriangleMesh& mesh, const UvMapParams& params)
{
    if (mesh.positions.empty() || mesh.triangles.empty())
        return;

    const float uvScale = (std::max)(1e-4f, params.worldScale);
    if (params.mode == UvMapMode::UvTransform)
    {
        mesh.uvs.resize(mesh.positions.size(), Vector2f::ZERO);
        const float rad = params.rotateDeg * kDegToRad;
        const float c = std::cos(rad);
        const float s = std::sin(rad);
        for (auto& uv : mesh.uvs)
        {
            const float x = uv.x * params.scale.x;
            const float y = uv.y * params.scale.y;
            uv = Vector2f(c * x - s * y + params.offset.x, s * x + c * y + params.offset.y);
        }
        return;
    }

    const AABB bounds = ComputePositionsBounds(mesh.positions);
    const Vector3f center = IsValidAabb3(bounds) ? (bounds.vMin + bounds.vMax) * 0.5f : Vector3f::ZERO;
    const float rad = params.rotateDeg * kDegToRad;
    const float rc = std::cos(rad), rs = std::sin(rad);

    auto transformUv = [&](float u, float v) -> Vector2f {
        const float x = u * params.scale.x;
        const float y = v * params.scale.y;
        return Vector2f(rc * x - rs * y + params.offset.x, rs * x + rc * y + params.offset.y);
    };

    // Unshare per-triangle corners when projecting to prevent seam tearing across projection axes.
    RawTriangleMesh out;
    out.materials = mesh.materials;
    out.processing = mesh.processing;
    out.positions.reserve(mesh.triangles.size() * 3);
    out.normals.reserve(mesh.triangles.size() * 3);
    out.uvs.reserve(mesh.triangles.size() * 3);
    out.triangles.reserve(mesh.triangles.size());

    const bool hasNormals = mesh.normals.size() == mesh.positions.size();
    for (const auto& t : mesh.triangles)
    {
        const Vector3f triN = NormalizeSafe(ComputeTriNormal(mesh, t));
        const int triAxis = DominantAxis(triN);
        std::array<Vector2f, 3> uvs{};
        for (int k = 0; k < 3; ++k)
        {
            const Vector3f& p = mesh.positions[t.idx[k]];
            const Vector3f rel = p - center;
            float u = 0.0f, v = 0.0f;
            if (params.mode == UvMapMode::TriplanarBox)
            {
                if (triAxis == 2)      { u = p.x / uvScale; v = p.y / uvScale; }
                else if (triAxis == 0) { u = p.y / uvScale; v = p.z / uvScale; }
                else                   { u = p.x / uvScale; v = p.z / uvScale; }
            }
            else if (params.mode == UvMapMode::Planar)
            {
                if (params.axis == 0)      { u = p.y / uvScale; v = p.z / uvScale; }
                else if (params.axis == 1) { u = p.x / uvScale; v = p.z / uvScale; }
                else                       { u = p.x / uvScale; v = p.y / uvScale; }
            }
            else if (params.mode == UvMapMode::Cylindrical)
            {
                const int a = std::clamp(params.axis, 0, 2);
                const int a0 = (a + 1) % 3;
                const int a1 = (a + 2) % 3;
                u = (std::atan2(rel[a1], rel[a0]) / kTwoPi) + 0.5f;
                v = p[a] / uvScale;
            }
            else // Spherical
            {
                const Vector3f dir = NormalizeSafe(rel, Vector3f::UNIT_X);
                u = (std::atan2(dir.y, dir.x) / kTwoPi) + 0.5f;
                v = (std::asin(std::clamp(dir.z, -1.0f, 1.0f)) / kPi) + 0.5f;
            }
            uvs[k] = Vector2f(u, v);
        }

        // Fix wrap-around seam for cylindrical/spherical triangles crossing atan2 discontinuity.
        if (params.mode == UvMapMode::Cylindrical || params.mode == UvMapMode::Spherical)
        {
            const float uMin = (std::min)((std::min)(uvs[0].x, uvs[1].x), uvs[2].x);
            const float uMax = (std::max)((std::max)(uvs[0].x, uvs[1].x), uvs[2].x);
            if (uMax - uMin > 0.5f)
            {
                for (int k = 0; k < 3; ++k)
                    if (uvs[k].x < 0.5f)
                        uvs[k].x += 1.0f;
            }
        }

        const auto base = static_cast<std::uint32_t>(out.positions.size());
        for (int k = 0; k < 3; ++k)
        {
            out.positions.push_back(mesh.positions[t.idx[k]]);
            if (mesh.masks.size() == mesh.positions.size())
                out.masks.push_back(mesh.masks[t.idx[k]]);
            out.normals.push_back(hasNormals ? mesh.normals[t.idx[k]] : Vector3f::ZERO);
            out.uvs.push_back(transformUv(uvs[k].x, uvs[k].y));
        }
        out.triangles.push_back({{base + 0, base + 1, base + 2}, t.matId});
    }
    mesh = std::move(out);
}

void AssignMaterialRaw(RawTriangleMesh& mesh, const std::string& newSlot, const std::string& fromSlot)
{
    const std::uint16_t targetId = mesh.materials.Intern(newSlot);
    if (fromSlot.empty())
    {
        for (auto& t : mesh.triangles)
            t.matId = targetId;
        return;
    }
    for (auto& t : mesh.triangles)
    {
        if (mesh.materials.NameOf(t.matId) == fromSlot)
            t.matId = targetId;
    }
}

bool FinalizeMesh(const RawTriangleMesh& raw,
    float creaseAngleDeg,
    const MeshEvalBudget& budget,
    ProceduralModelData& outModel,
    std::string& error)
{
    outModel = ProceduralModelData{};
    outModel.processing = raw.processing;
    if (raw.positions.empty() || raw.triangles.empty())
    {
        error = "FinalizeMesh: empty input mesh.";
        return false;
    }

    struct CleanTri
    {
        std::array<Vector3f, 3> pos{};
        std::array<Vector2f, 3> uv{};
        std::array<VertexMasks, 3> masks{};
        Vector3f faceNormal{};
        float area2 = 0.0f;
        std::uint16_t matId = 0;
    };

    const bool hasUvs = raw.uvs.size() == raw.positions.size();
    std::vector<CleanTri> tris;
    tris.reserve(raw.triangles.size());
    for (const auto& t : raw.triangles)
    {
        if (t.idx[0] >= raw.positions.size() || t.idx[1] >= raw.positions.size() || t.idx[2] >= raw.positions.size())
        {
            ++outModel.degenerateRemoved;
            continue;
        }
        const Vector3f& p0 = raw.positions[t.idx[0]];
        const Vector3f& p1 = raw.positions[t.idx[1]];
        const Vector3f& p2 = raw.positions[t.idx[2]];
        if (!IsFiniteVec3(p0) || !IsFiniteVec3(p1) || !IsFiniteVec3(p2))
        {
            ++outModel.degenerateRemoved;
            continue;
        }
        const Vector3f cross = Vector3f::Cross(p1 - p0, p2 - p0);
        const float area2 = cross.Length();
        if (!(area2 > 1e-10f) || !std::isfinite(area2))
        {
            ++outModel.degenerateRemoved;
            continue;
        }
        CleanTri ct;
        ct.pos = {p0, p1, p2};
        ct.uv = {
            hasUvs ? raw.uvs[t.idx[0]] : Vector2f::ZERO,
            hasUvs ? raw.uvs[t.idx[1]] : Vector2f::ZERO,
            hasUvs ? raw.uvs[t.idx[2]] : Vector2f::ZERO,
        };
        for (auto& uv : ct.uv)
        {
            if (!std::isfinite(uv.x)) uv.x = 0.0f;
            if (!std::isfinite(uv.y)) uv.y = 0.0f;
        }
        if (raw.masks.size() == raw.positions.size())
            for (int k = 0; k < 3; ++k)
                ct.masks[k] = raw.masks[t.idx[k]];
        ct.faceNormal = cross * (1.0f / area2);
        ct.area2 = area2;
        ct.matId = t.matId;
        tris.push_back(ct);
    }

    if (tris.empty())
    {
        error = "FinalizeMesh: all triangles were degenerate or invalid.";
        return false;
    }

    // Group triangles by material slot name (sorted deterministically).
    std::map<std::string, std::vector<std::size_t>> matBuckets;
    for (std::size_t i = 0; i < tris.size(); ++i)
        matBuckets[raw.materials.NameOf(tris[i].matId)].push_back(i);

    // Build smooth-group vertex lookup using crease angle & position hash.
    const float cosCrease = std::cos(std::clamp(creaseAngleDeg, 0.0f, 180.0f) * kDegToRad);
    std::unordered_map<std::uint64_t, std::vector<std::pair<Vector3f, float>>> posFaceAccum;
    std::vector<std::uint64_t> triPosKeys;
    triPosKeys.reserve(tris.size() * 3);
    for (const auto& ct : tris)
    {
        for (int k = 0; k < 3; ++k)
        {
            const std::uint64_t key = QuantizePosKey(ct.pos[k]);
            triPosKeys.push_back(key);
            posFaceAccum[key].emplace_back(ct.faceNormal, ct.area2);
        }
    }

    // Deduplicate identical (position, quantized normal, uv, material) vertices while keeping creases split.
    struct WeldKey
    {
        std::int32_t px, py, pz;
        std::int16_t nx, ny, nz;
        std::int32_t u, v;
        std::uint16_t mat;
        VertexMasks masks;
        bool operator<(const WeldKey& o) const
        {
            if (mat != o.mat) return mat < o.mat;
            if (masks != o.masks)
                return masks < o.masks;
            if (px != o.px) return px < o.px;
            if (py != o.py) return py < o.py;
            if (pz != o.pz) return pz < o.pz;
            if (nx != o.nx) return nx < o.nx;
            if (ny != o.ny) return ny < o.ny;
            if (nz != o.nz) return nz < o.nz;
            if (u != o.u) return u < o.u;
            return v < o.v;
        }
    };

    std::vector<Vector3f> positions;
    std::vector<Vector3f> normals;
    std::vector<Vector2f> uvs;
    std::map<WeldKey, std::uint32_t> weldMap;
    positions.reserve(tris.size());
    normals.reserve(tris.size());
    uvs.reserve(tris.size());
    outModel.indices.reserve(tris.size() * 3);

    for (const auto& [slotName, bucket] : matBuckets)
    {
        ProceduralSubMesh sm;
        sm.materialSlot = slotName;
        sm.firstIndex = static_cast<std::uint32_t>(outModel.indices.size());
        for (const std::size_t ti : bucket)
        {
            const auto& ct = tris[ti];
            for (int k = 0; k < 3; ++k)
            {
                Vector3f smoothN = Vector3f::ZERO;
                const auto& incident = posFaceAccum[triPosKeys[ti * 3 + k]];
                for (const auto& [fn, area2] : incident)
                {
                    if (Vector3f::Dot(fn, ct.faceNormal) >= cosCrease)
                        smoothN += fn * area2;
                }
                smoothN = NormalizeSafe(smoothN, ct.faceNormal);

                const Vector3f& p = ct.pos[k];
                const Vector2f& uv = ct.uv[k];
                const WeldKey wk{
                    static_cast<std::int32_t>(std::llround(p.x * 10000.0)),
                    static_cast<std::int32_t>(std::llround(p.y * 10000.0)),
                    static_cast<std::int32_t>(std::llround(p.z * 10000.0)),
                    static_cast<std::int16_t>(std::llround(smoothN.x * 1000.0)),
                    static_cast<std::int16_t>(std::llround(smoothN.y * 1000.0)),
                    static_cast<std::int16_t>(std::llround(smoothN.z * 1000.0)),
                    static_cast<std::int32_t>(std::llround(uv.x * 10000.0)),
                    static_cast<std::int32_t>(std::llround(uv.y * 10000.0)),
                    ct.matId,
                    ct.masks[k],
                };
                std::uint32_t vIdx = 0;
                if (const auto it = weldMap.find(wk); it != weldMap.end())
                {
                    vIdx = it->second;
                }
                else
                {
                    vIdx = static_cast<std::uint32_t>(positions.size());
                    positions.push_back(p);
                    normals.push_back(smoothN);
                    uvs.push_back(uv);
                    if (!raw.masks.empty())
                        outModel.masks.push_back(ct.masks[k]);
                    weldMap.emplace(wk, vIdx);
                    if (positions.size() > budget.maxVertices)
                    {
                        error = "FinalizeMesh: vertex count exceeded budget.";
                        return false;
                    }
                }
                outModel.indices.push_back(vIdx);
                sm.bounds.Merge(p);
                outModel.bounds.Merge(p);
            }
        }
        sm.indexCount = static_cast<std::uint32_t>(outModel.indices.size()) - sm.firstIndex;
        if (sm.indexCount > 0)
            outModel.subMeshes.push_back(std::move(sm));
    }

    const std::size_t triCount = outModel.indices.size() / 3;
    if (triCount > budget.maxTriangles)
    {
        error = "FinalizeMesh: triangle count exceeded budget.";
        return false;
    }

    std::vector<Vector4f> tangents(positions.size(), Vector4f::ZERO);
    CalculateTangentArray(static_cast<long>(positions.size()),
        positions.data(), normals.data(), uvs.data(),
        static_cast<long>(triCount), outModel.indices.data(), tangents.data());

    outModel.vertices.resize(positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i)
    {
        auto& v = outModel.vertices[i];
        v.position = {positions[i].x, positions[i].y, positions[i].z};
        v.normal = {normals[i].x, normals[i].y, normals[i].z};
        Vector4f t = tangents[i];
        if (std::fabs(t.w) < 0.5f || !std::isfinite(t.x) || !std::isfinite(t.y) || !std::isfinite(t.z))
        {
            const Vector3f fb = OrthogonalFallback(normals[i]);
            t = Vector4f(fb.x, fb.y, fb.z, 1.0f);
        }
        v.tangent = {t.x, t.y, t.z, t.w};
        v.uv0 = {uvs[i].x, uvs[i].y};
    }
    return true;
}

} // namespace Aurora::MeshGen
