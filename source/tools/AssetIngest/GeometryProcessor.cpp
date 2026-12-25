#include "GeometryProcessor.h"

#include "Math/Vector.h"
#include "Scene/TangentSpace.h"
#include "meshoptimizer.h"
#include "tinygltf/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <unordered_map>

namespace Aurora::Ingest
{
namespace
{

using nlohmann::json;

Vector3f ToVec3(const std::array<float, 3>& a)
{
    return Vector3f(a[0], a[1], a[2]);
}

bool IsValidAabb(const AABB& box)
{
    return box.vMin.x <= box.vMax.x && box.vMin.y <= box.vMax.y && box.vMin.z <= box.vMax.z;
}

AABB ComputeVerticesBounds(const std::vector<GltfStaticVertex>& vertices)
{
    AABB box;
    for (const auto& v : vertices)
        box.Merge(Vector3f(v.position[0], v.position[1], v.position[2]));
    return box;
}

void RepairNormalsAndTangents(std::vector<GltfStaticVertex>& vertices, const std::vector<std::uint32_t>& indices)
{
    if (vertices.empty() || indices.size() < 3)
        return;

    std::size_t badNormals = 0;
    std::size_t badTangents = 0;
    for (const auto& v : vertices)
    {
        const float nLenSq = v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2];
        if (!std::isfinite(nLenSq) || nLenSq < 1e-6f)
            ++badNormals;
        const float tLenSq = v.tangent[0] * v.tangent[0] + v.tangent[1] * v.tangent[1] + v.tangent[2] * v.tangent[2];
        if (!std::isfinite(tLenSq) || tLenSq < 1e-6f || std::fabs(v.tangent[3]) < 0.5f)
            ++badTangents;
    }

    if (badNormals > 0)
    {
        std::vector<Vector3f> accum(vertices.size(), Vector3f::ZERO);
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3)
        {
            const std::uint32_t i0 = indices[i];
            const std::uint32_t i1 = indices[i + 1];
            const std::uint32_t i2 = indices[i + 2];
            if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size())
                continue;
            const Vector3f p0 = ToVec3(vertices[i0].position);
            const Vector3f p1 = ToVec3(vertices[i1].position);
            const Vector3f p2 = ToVec3(vertices[i2].position);
            const Vector3f fn = Vector3f::Cross(p1 - p0, p2 - p0);
            accum[i0] += fn;
            accum[i1] += fn;
            accum[i2] += fn;
        }
        for (std::size_t i = 0; i < vertices.size(); ++i)
        {
            const float curLenSq = vertices[i].normal[0] * vertices[i].normal[0] +
                vertices[i].normal[1] * vertices[i].normal[1] +
                vertices[i].normal[2] * vertices[i].normal[2];
            if (!std::isfinite(curLenSq) || curLenSq < 1e-6f)
            {
                Vector3f n = accum[i];
                const float len = n.Length();
                if (len > 1e-6f)
                    n /= len;
                else
                    n = Vector3f(0.0f, 0.0f, 1.0f);
                vertices[i].normal = {n.x, n.y, n.z};
            }
        }
    }

    // Ensure unit-length normals
    for (auto& v : vertices)
    {
        const float len = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
        if (len > 1e-6f && std::isfinite(len))
        {
            v.normal[0] /= len;
            v.normal[1] /= len;
            v.normal[2] /= len;
        }
        else
        {
            v.normal = {0.0f, 0.0f, 1.0f};
        }
    }

    if (badTangents > 0)
    {
        std::vector<Vector3f> pos(vertices.size());
        std::vector<Vector3f> nrm(vertices.size());
        std::vector<Vector2f> uvs(vertices.size());
        std::vector<Vector4f> tans(vertices.size(), Vector4f(1.0f, 0.0f, 0.0f, 1.0f));
        for (std::size_t i = 0; i < vertices.size(); ++i)
        {
            pos[i] = ToVec3(vertices[i].position);
            nrm[i] = ToVec3(vertices[i].normal);
            uvs[i] = Vector2f(vertices[i].uv0[0], vertices[i].uv0[1]);
        }
        CalculateTangentArray(static_cast<long>(vertices.size()), pos.data(), nrm.data(), uvs.data(),
            static_cast<long>(indices.size() / 3), indices.data(), tans.data());
        for (std::size_t i = 0; i < vertices.size(); ++i)
        {
            const float curLenSq = vertices[i].tangent[0] * vertices[i].tangent[0] +
                vertices[i].tangent[1] * vertices[i].tangent[1] +
                vertices[i].tangent[2] * vertices[i].tangent[2];
            if (!std::isfinite(curLenSq) || curLenSq < 1e-6f || std::fabs(vertices[i].tangent[3]) < 0.5f)
            {
                Vector3f t(tans[i].x, tans[i].y, tans[i].z);
                float w = tans[i].w;
                if (!std::isfinite(t.LengthSQ()) || t.LengthSQ() < 1e-6f || std::fabs(w) < 0.5f)
                {
                    const Vector3f n = nrm[i];
                    const Vector3f ref = std::fabs(n.z) < 0.9f ? Vector3f::UNIT_Z : Vector3f::UNIT_X;
                    t = Vector3f::Cross(ref, n);
                    const float tl = t.Length();
                    t = tl > 1e-6f ? (t / tl) : Vector3f::UNIT_X;
                    w = 1.0f;
                }
                else
                {
                    t.Normalize();
                    w = w >= 0.0f ? 1.0f : -1.0f;
                }
                vertices[i].tangent = {t.x, t.y, t.z, w};
            }
        }
    }
}

struct SplitSubMesh
{
    std::uint32_t materialSlot = 0;
    std::vector<std::uint32_t> indices;
};

struct WorkingLod
{
    std::vector<GltfStaticVertex> vertices;
    std::vector<SplitSubMesh> subMeshes;
    float geometricError = 0.0f;
};

std::uint32_t CountTriangles(const WorkingLod& lod)
{
    std::uint32_t tris = 0;
    for (const auto& sm : lod.subMeshes)
        tris += static_cast<std::uint32_t>(sm.indices.size() / 3u);
    return tris;
}

void WeldAndOptimizeLod(WorkingLod& lod)
{
    if (lod.vertices.empty() || lod.subMeshes.empty())
        return;

    // Flatten indices to weld identical 48B vertices across all submeshes of this LOD.
    std::vector<std::uint32_t> flatIndices;
    std::vector<std::size_t> subSizes;
    subSizes.reserve(lod.subMeshes.size());
    for (const auto& sm : lod.subMeshes)
    {
        subSizes.push_back(sm.indices.size());
        flatIndices.insert(flatIndices.end(), sm.indices.begin(), sm.indices.end());
    }
    if (flatIndices.empty())
        return;

    std::vector<unsigned int> remap(lod.vertices.size());
    const std::size_t uniqueCount = meshopt_generateVertexRemap(
        remap.data(), flatIndices.data(), flatIndices.size(),
        lod.vertices.data(), lod.vertices.size(), sizeof(GltfStaticVertex));

    std::vector<GltfStaticVertex> weldedVerts(uniqueCount);
    meshopt_remapVertexBuffer(weldedVerts.data(), lod.vertices.data(), lod.vertices.size(),
        sizeof(GltfStaticVertex), remap.data());

    std::vector<std::uint32_t> remappedFlat(flatIndices.size());
    meshopt_remapIndexBuffer(remappedFlat.data(), flatIndices.data(), flatIndices.size(), remap.data());

    // Optimize vertex cache and overdraw per submesh, then optimize vertex fetch across whole LOD.
    std::size_t cursor = 0;
    std::vector<std::uint32_t> combinedOpt;
    combinedOpt.reserve(remappedFlat.size());
    std::vector<SplitSubMesh> nonEmptySubs;
    for (std::size_t s = 0; s < lod.subMeshes.size(); ++s)
    {
        const std::size_t count = subSizes[s];
        if (count >= 3)
        {
            std::vector<std::uint32_t> vcache(count);
            meshopt_optimizeVertexCache(vcache.data(), remappedFlat.data() + cursor, count, uniqueCount);
            std::vector<std::uint32_t> overdraw(count);
            meshopt_optimizeOverdraw(overdraw.data(), vcache.data(), count,
                &weldedVerts[0].position[0], uniqueCount, sizeof(GltfStaticVertex), 1.05f);
            SplitSubMesh sm;
            sm.materialSlot = lod.subMeshes[s].materialSlot;
            sm.indices = std::move(overdraw);
            combinedOpt.insert(combinedOpt.end(), sm.indices.begin(), sm.indices.end());
            nonEmptySubs.push_back(std::move(sm));
        }
        cursor += count;
    }

    if (combinedOpt.empty())
    {
        lod.vertices.clear();
        lod.subMeshes.clear();
        return;
    }

    std::vector<GltfStaticVertex> fetchedVerts(uniqueCount);
    const std::size_t finalVertCount = meshopt_optimizeVertexFetch(
        fetchedVerts.data(), combinedOpt.data(), combinedOpt.size(),
        weldedVerts.data(), uniqueCount, sizeof(GltfStaticVertex));
    fetchedVerts.resize(finalVertCount);

    cursor = 0;
    for (auto& sm : nonEmptySubs)
    {
        const std::size_t n = sm.indices.size();
        sm.indices.assign(combinedOpt.begin() + static_cast<std::ptrdiff_t>(cursor),
            combinedOpt.begin() + static_cast<std::ptrdiff_t>(cursor + n));
        cursor += n;
    }

    lod.vertices = std::move(fetchedVerts);
    lod.subMeshes = std::move(nonEmptySubs);
}

WorkingLod BuildWorkingLodFromSource(const SourceMeshLod& src)
{
    WorkingLod out;
    out.vertices = src.vertices;
    if (src.subMeshes.empty())
    {
        SplitSubMesh sm;
        sm.materialSlot = 0u;
        sm.indices = src.indices;
        out.subMeshes.push_back(std::move(sm));
    }
    else
    {
        // Group submeshes sharing the same material slot for cleaner draw calls and simplification.
        std::map<std::uint32_t, std::vector<std::uint32_t>> byMat;
        for (const auto& sm : src.subMeshes)
        {
            const std::size_t end = (std::min)(src.indices.size(),
                static_cast<std::size_t>(sm.firstIndex) + static_cast<std::size_t>(sm.indexCount));
            if (sm.firstIndex >= end)
                continue;
            auto& dst = byMat[sm.materialSlot];
            dst.insert(dst.end(),
                src.indices.begin() + static_cast<std::ptrdiff_t>(sm.firstIndex),
                src.indices.begin() + static_cast<std::ptrdiff_t>(end));
        }
        for (auto& [matSlot, idx] : byMat)
        {
            if (idx.size() >= 3)
                out.subMeshes.push_back(SplitSubMesh{matSlot, std::move(idx)});
        }
    }

    // Repair missing normals/tangents across the LOD before welding.
    std::vector<std::uint32_t> allIndices;
    for (const auto& sm : out.subMeshes)
        allIndices.insert(allIndices.end(), sm.indices.begin(), sm.indices.end());
    RepairNormalsAndTangents(out.vertices, allIndices);
    WeldAndOptimizeLod(out);
    return out;
}

bool SimplifyLodLevel(const WorkingLod& baseLod, float ratio, float targetError, std::uint32_t minLodTris,
    WorkingLod& outLod)
{
    outLod = {};
    const std::uint32_t baseTris = CountTriangles(baseLod);
    if (baseTris == 0)
        return false;

    const std::uint32_t targetTotalTris = (std::max)(minLodTris,
        static_cast<std::uint32_t>(std::lround(static_cast<double>(baseTris) * static_cast<double>(ratio))));

    // Build interleaved attribute buffer [nx, ny, nz, u, v] for attribute-preserving simplification.
    struct SimplifyAttrs
    {
        float n[3];
        float uv[2];
    };
    std::vector<SimplifyAttrs> attrs(baseLod.vertices.size());
    for (std::size_t i = 0; i < baseLod.vertices.size(); ++i)
    {
        attrs[i].n[0] = baseLod.vertices[i].normal[0];
        attrs[i].n[1] = baseLod.vertices[i].normal[1];
        attrs[i].n[2] = baseLod.vertices[i].normal[2];
        attrs[i].uv[0] = baseLod.vertices[i].uv0[0];
        attrs[i].uv[1] = baseLod.vertices[i].uv0[1];
    }
    static constexpr float kAttrWeights[5] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f};

    outLod.vertices = baseLod.vertices;
    float maxRelError = 0.0f;

    for (const auto& sm : baseLod.subMeshes)
    {
        const std::size_t smTris = sm.indices.size() / 3u;
        if (smTris == 0)
            continue;
        const std::size_t desiredTris = (std::max)(std::size_t{4},
            static_cast<std::size_t>(std::lround(static_cast<double>(smTris) *
                (static_cast<double>(targetTotalTris) / static_cast<double>(baseTris)))));
        const std::size_t targetIndexCount = desiredTris * 3u;

        std::vector<unsigned int> simplified(sm.indices.size());
        float err = 0.0f;
        std::size_t newCount = meshopt_simplifyWithAttributes(
            simplified.data(), sm.indices.data(), sm.indices.size(),
            &baseLod.vertices[0].position[0], baseLod.vertices.size(), sizeof(GltfStaticVertex),
            &attrs[0].n[0], sizeof(SimplifyAttrs), kAttrWeights, 5, nullptr,
            targetIndexCount, targetError, 0u, &err);

        // If attribute seams prevented meaningful reduction, retry with permissive collapse.
        if (newCount > sm.indices.size() * 85 / 100 && targetIndexCount < sm.indices.size() * 80 / 100)
        {
            float fallbackErr = 0.0f;
            const std::size_t fallbackCount = meshopt_simplify(
                simplified.data(), sm.indices.data(), sm.indices.size(),
                &baseLod.vertices[0].position[0], baseLod.vertices.size(), sizeof(GltfStaticVertex),
                targetIndexCount, (std::min)(0.5f, targetError * 2.5f), meshopt_SimplifyPermissive, &fallbackErr);
            if (fallbackCount >= 3 && fallbackCount < newCount)
            {
                newCount = fallbackCount;
                err = fallbackErr;
            }
        }
        // Final fallback to sloppy simplifier for extremely disconnected/noisy scans when needed.
        if (newCount > sm.indices.size() * 90 / 100 && targetIndexCount < sm.indices.size() * 60 / 100)
        {
            float sloppyErr = 0.0f;
            const std::size_t sloppyCount = meshopt_simplifySloppy(
                simplified.data(), sm.indices.data(), sm.indices.size(),
                &baseLod.vertices[0].position[0], baseLod.vertices.size(), sizeof(GltfStaticVertex),
                nullptr, targetIndexCount, (std::min)(0.5f, targetError * 3.0f), &sloppyErr);
            if (sloppyCount >= 3 && sloppyCount < newCount)
            {
                newCount = sloppyCount;
                err = sloppyErr;
            }
        }

        if (newCount >= 3)
        {
            simplified.resize(newCount);
            SplitSubMesh outSm;
            outSm.materialSlot = sm.materialSlot;
            outSm.indices = std::move(simplified);
            outLod.subMeshes.push_back(std::move(outSm));
            maxRelError = (std::max)(maxRelError, err);
        }
    }

    if (outLod.subMeshes.empty())
        return false;

    const float scale = meshopt_simplifyScale(
        &baseLod.vertices[0].position[0], baseLod.vertices.size(), sizeof(GltfStaticVertex));
    outLod.geometricError = maxRelError * scale;
    WeldAndOptimizeLod(outLod);
    return CountTriangles(outLod) >= 1u;
}

// Quantized spatial key so UV/normal seams do not register as topological naked boundary edges.
struct QuantizedPosKey
{
    std::int64_t x = 0;
    std::int64_t y = 0;
    std::int64_t z = 0;

    bool operator==(const QuantizedPosKey& o) const { return x == o.x && y == o.y && z == o.z; }
    bool operator<(const QuantizedPosKey& o) const
    {
        if (x != o.x) return x < o.x;
        if (y != o.y) return y < o.y;
        return z < o.z;
    }
};

struct QuantizedPosHash
{
    std::size_t operator()(const QuantizedPosKey& k) const
    {
        const std::uint64_t a = static_cast<std::uint64_t>(k.x) * 73856093ull;
        const std::uint64_t b = static_cast<std::uint64_t>(k.y) * 19349663ull;
        const std::uint64_t c = static_cast<std::uint64_t>(k.z) * 83492791ull;
        return static_cast<std::size_t>(a ^ b ^ c);
    }
};

struct EdgeKey
{
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    bool operator==(const EdgeKey& o) const { return a == o.a && b == o.b; }
};

struct EdgeKeyHash
{
    std::size_t operator()(const EdgeKey& e) const
    {
        return static_cast<std::size_t>((static_cast<std::uint64_t>(e.a) << 32) | e.b);
    }
};

void ComputePhysicalAndBottomMetrics(const WorkingLod& lod0, const AABB& bounds, const std::string& category,
    AssetMetrics& outMetrics)
{
    const Vector3f dims = IsValidAabb(bounds) ? (bounds.vMax - bounds.vMin) : Vector3f::ZERO;
    outMetrics.dimensionsM = {dims.x, dims.y, dims.z};

    const float cx = 0.5f * (bounds.vMin.x + bounds.vMax.x);
    const float cy = 0.5f * (bounds.vMin.y + bounds.vMax.y);
    float maxRadiusSq = 0.0f;
    for (const auto& v : lod0.vertices)
    {
        const float dx = v.position[0] - cx;
        const float dy = v.position[1] - cy;
        const float rSq = dx * dx + dy * dy;
        if (rSq > maxRadiusSq)
            maxRadiusSq = rSq;
    }
    outMetrics.footprintRadiusM = std::sqrt(maxRadiusSq);

    // Build position-welded vertex IDs for topological boundary edge analysis.
    std::unordered_map<QuantizedPosKey, std::uint32_t, QuantizedPosHash> posMap;
    posMap.reserve(lod0.vertices.size());
    std::vector<std::uint32_t> posId(lod0.vertices.size(), 0u);
    std::vector<Vector3f> uniquePos;
    uniquePos.reserve(lod0.vertices.size());

    for (std::size_t i = 0; i < lod0.vertices.size(); ++i)
    {
        const auto& p = lod0.vertices[i].position;
        QuantizedPosKey k{
            static_cast<std::int64_t>(std::llround(static_cast<double>(p[0]) * 10000.0)),
            static_cast<std::int64_t>(std::llround(static_cast<double>(p[1]) * 10000.0)),
            static_cast<std::int64_t>(std::llround(static_cast<double>(p[2]) * 10000.0)),
        };
        auto [it, inserted] = posMap.emplace(k, static_cast<std::uint32_t>(uniquePos.size()));
        if (inserted)
            uniquePos.emplace_back(p[0], p[1], p[2]);
        posId[i] = it->second;
    }

    std::unordered_map<EdgeKey, std::uint32_t, EdgeKeyHash> edgeCounts;
    for (const auto& sm : lod0.subMeshes)
    {
        for (std::size_t i = 0; i + 2 < sm.indices.size(); i += 3)
        {
            const std::uint32_t v0 = posId[sm.indices[i]];
            const std::uint32_t v1 = posId[sm.indices[i + 1]];
            const std::uint32_t v2 = posId[sm.indices[i + 2]];
            if (v0 == v1 || v1 == v2 || v2 == v0)
                continue;
            const std::pair<std::uint32_t, std::uint32_t> edges[3] = {{v0, v1}, {v1, v2}, {v2, v0}};
            for (const auto& [a, b] : edges)
            {
                EdgeKey ek{(std::min)(a, b), (std::max)(a, b)};
                ++edgeCounts[ek];
            }
        }
    }

    const float zBand = bounds.vMin.z + (std::max)(0.05f, dims.z * 0.15f);
    double bottomOpenLength = 0.0;
    for (const auto& [ek, count] : edgeCounts)
    {
        if (count != 1u)
            continue;
        const Vector3f& pa = uniquePos[ek.a];
        const Vector3f& pb = uniquePos[ek.b];
        if (pa.z <= zBand && pb.z <= zBand)
            bottomOpenLength += static_cast<double>((pb - pa).Length());
    }

    const double refPerimeter = (std::max)(0.1, 2.0 * 3.14159265358979323846 * (std::max)(outMetrics.footprintRadiusM, 0.05f));
    outMetrics.bottomOpenRatio = std::clamp(static_cast<float>(bottomOpenLength / refPerimeter), 0.0f, 1.0f);

    if (category == "tree")
    {
        outMetrics.recommendedSinkM = {0.05f, 0.18f};
        outMetrics.maxSlopeDeg = 30.0f;
        outMetrics.alignToNormal = false;
    }
    else if (category == "shrub" || category == "foliage")
    {
        outMetrics.recommendedSinkM = {0.02f, 0.08f};
        outMetrics.maxSlopeDeg = 40.0f;
        outMetrics.alignToNormal = false;
    }
    else if (outMetrics.bottomOpenRatio >= 0.15f)
    {
        const float minSink = std::clamp(dims.z * 0.06f * (0.5f + outMetrics.bottomOpenRatio), 0.04f, 0.25f);
        const float maxSink = std::clamp(minSink * 2.2f, minSink + 0.05f, 0.45f);
        outMetrics.recommendedSinkM = {minSink, maxSink};
        outMetrics.maxSlopeDeg = 45.0f;
        outMetrics.alignToNormal = (category == "rock" || category == "debris");
    }
    else
    {
        const float minSink = std::clamp(dims.z * 0.015f, 0.01f, 0.04f);
        const float maxSink = std::clamp(minSink * 2.5f, minSink + 0.02f, 0.10f);
        outMetrics.recommendedSinkM = {minSink, maxSink};
        outMetrics.maxSlopeDeg = 45.0f;
        outMetrics.alignToNormal = (category == "rock" || category == "debris");
    }
}

struct HullFace
{
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::uint32_t c = 0;
    Vector3f normal = Vector3f::ZERO;
    float d = 0.0f; // plane: dot(normal, p) + d = 0
    bool active = true;
};

bool MakeHullFace(const std::vector<Vector3f>& pts, std::uint32_t a, std::uint32_t b, std::uint32_t c,
    const Vector3f& interiorPoint, HullFace& outFace)
{
    Vector3f n = Vector3f::Cross(pts[b] - pts[a], pts[c] - pts[a]);
    const float len = n.Length();
    if (!std::isfinite(len) || len < 1e-8f)
        return false;
    n /= len;
    if (Vector3f::Dot(n, interiorPoint - pts[a]) > 0.0f)
    {
        std::swap(b, c);
        n = -n;
    }
    outFace.a = a;
    outFace.b = b;
    outFace.c = c;
    outFace.normal = n;
    outFace.d = -Vector3f::Dot(n, pts[a]);
    outFace.active = true;
    return true;
}

ColliderProxy BuildBoxFallback(const AABB& bounds)
{
    ColliderProxy proxy;
    proxy.kind = "box";
    if (IsValidAabb(bounds))
    {
        proxy.boxMin = {bounds.vMin.x, bounds.vMin.y, bounds.vMin.z};
        proxy.boxMax = {bounds.vMax.x, bounds.vMax.y, bounds.vMax.z};
    }
    return proxy;
}

ColliderProxy BuildTreeCapsuleCollider(const std::vector<GltfStaticVertex>& vertices, const AABB& bounds)
{
    const Vector3f dims = bounds.vMax - bounds.vMin;
    const float trunkTop = bounds.vMin.z + (std::min)(3.0f, dims.z * 0.35f);
    const float cx = 0.5f * (bounds.vMin.x + bounds.vMax.x);
    const float cy = 0.5f * (bounds.vMin.y + bounds.vMax.y);
    std::vector<float> radii;
    for (const auto& v : vertices)
    {
        if (v.position[2] <= trunkTop)
        {
            const float dx = v.position[0] - cx;
            const float dy = v.position[1] - cy;
            radii.push_back(std::sqrt(dx * dx + dy * dy));
        }
    }
    if (radii.size() < 4)
        return BuildBoxFallback(bounds);

    std::sort(radii.begin(), radii.end());
    const float radius = std::clamp(radii[(radii.size() * 75) / 100], 0.08f, (std::max)(dims.x, dims.y) * 0.5f);
    ColliderProxy proxy;
    proxy.kind = "capsule";
    proxy.capsuleRadius = radius;
    proxy.capsuleHeight = (std::max)(dims.z, radius * 2.0f);
    proxy.capsuleBase = {cx, cy, bounds.vMin.z};
    proxy.boxMin = {bounds.vMin.x, bounds.vMin.y, bounds.vMin.z};
    proxy.boxMax = {bounds.vMax.x, bounds.vMax.y, bounds.vMax.z};
    return proxy;
}

} // namespace

ColliderProxy BuildConvexHullCollider(const std::vector<GltfStaticVertex>& vertices,
    const AABB& bounds, std::uint32_t maxVertices)
{
    if (vertices.size() < 4 || !IsValidAabb(bounds))
        return BuildBoxFallback(bounds);

    const Vector3f dims = bounds.vMax - bounds.vMin;
    const float diag = dims.Length();
    if (!std::isfinite(diag) || diag < 1e-4f)
        return BuildBoxFallback(bounds);

    // Spatial quantization deduplication to keep hull solver fast and deterministic.
    const float cellSize = (std::max)(diag / 64.0f, 1e-4f);
    std::unordered_map<QuantizedPosKey, Vector3f, QuantizedPosHash> sampled;
    sampled.reserve((std::min)(vertices.size(), std::size_t{2048}));
    for (const auto& v : vertices)
    {
        const Vector3f p(v.position[0], v.position[1], v.position[2]);
        QuantizedPosKey key{
            static_cast<std::int64_t>(std::floor(p.x / cellSize)),
            static_cast<std::int64_t>(std::floor(p.y / cellSize)),
            static_cast<std::int64_t>(std::floor(p.z / cellSize)),
        };
        sampled.emplace(key, p);
    }
    std::vector<Vector3f> pts;
    pts.reserve(sampled.size());
    for (const auto& [_, p] : sampled)
        pts.push_back(p);
    if (pts.size() < 4)
        return BuildBoxFallback(bounds);

    // 1. Find initial non-degenerate tetrahedron from extreme points.
    std::size_t iMinX = 0, iMaxX = 0, iMinY = 0, iMaxY = 0, iMinZ = 0, iMaxZ = 0;
    for (std::size_t i = 1; i < pts.size(); ++i)
    {
        if (pts[i].x < pts[iMinX].x) iMinX = i;
        if (pts[i].x > pts[iMaxX].x) iMaxX = i;
        if (pts[i].y < pts[iMinY].y) iMinY = i;
        if (pts[i].y > pts[iMaxY].y) iMaxY = i;
        if (pts[i].z < pts[iMinZ].z) iMinZ = i;
        if (pts[i].z > pts[iMaxZ].z) iMaxZ = i;
    }
    const std::array<std::size_t, 6> extremes{iMinX, iMaxX, iMinY, iMaxY, iMinZ, iMaxZ};
    std::size_t p0 = 0, p1 = 0;
    float bestDistSq = -1.0f;
    for (std::size_t a = 0; a < extremes.size(); ++a)
    {
        for (std::size_t b = a + 1; b < extremes.size(); ++b)
        {
            const float dSq = (pts[extremes[b]] - pts[extremes[a]]).LengthSQ();
            if (dSq > bestDistSq)
            {
                bestDistSq = dSq;
                p0 = extremes[a];
                p1 = extremes[b];
            }
        }
    }
    if (bestDistSq < 1e-8f)
        return BuildBoxFallback(bounds);

    const Vector3f edge01 = pts[p1] - pts[p0];
    std::size_t p2 = p0;
    float bestAreaSq = -1.0f;
    for (std::size_t i = 0; i < pts.size(); ++i)
    {
        if (i == p0 || i == p1)
            continue;
        const float areaSq = Vector3f::Cross(edge01, pts[i] - pts[p0]).LengthSQ();
        if (areaSq > bestAreaSq)
        {
            bestAreaSq = areaSq;
            p2 = i;
        }
    }
    if (bestAreaSq < 1e-10f)
        return BuildBoxFallback(bounds);

    Vector3f triNormal = Vector3f::Cross(pts[p1] - pts[p0], pts[p2] - pts[p0]);
    triNormal.Normalize();
    std::size_t p3 = p0;
    float bestPlaneDist = -1.0f;
    for (std::size_t i = 0; i < pts.size(); ++i)
    {
        if (i == p0 || i == p1 || i == p2)
            continue;
        const float d = std::fabs(Vector3f::Dot(triNormal, pts[i] - pts[p0]));
        if (d > bestPlaneDist)
        {
            bestPlaneDist = d;
            p3 = i;
        }
    }
    const float eps = diag * 1e-4f;
    if (bestPlaneDist <= eps)
        return BuildBoxFallback(bounds);

    const Vector3f interior = (pts[p0] + pts[p1] + pts[p2] + pts[p3]) * 0.25f;
    std::vector<HullFace> faces;
    faces.reserve(256);
    const std::array<std::array<std::uint32_t, 3>, 4> initTris{{
        {static_cast<std::uint32_t>(p0), static_cast<std::uint32_t>(p1), static_cast<std::uint32_t>(p2)},
        {static_cast<std::uint32_t>(p0), static_cast<std::uint32_t>(p2), static_cast<std::uint32_t>(p3)},
        {static_cast<std::uint32_t>(p0), static_cast<std::uint32_t>(p3), static_cast<std::uint32_t>(p1)},
        {static_cast<std::uint32_t>(p1), static_cast<std::uint32_t>(p3), static_cast<std::uint32_t>(p2)},
    }};
    for (const auto& t : initTris)
    {
        HullFace f;
        if (!MakeHullFace(pts, t[0], t[1], t[2], interior, f))
            return BuildBoxFallback(bounds);
        faces.push_back(f);
    }

    std::vector<bool> used(pts.size(), false);
    used[p0] = used[p1] = used[p2] = used[p3] = true;
    std::uint32_t hullVertCount = 4u;
    const std::uint32_t vertexBudget = (std::max)(std::uint32_t{4}, maxVertices);

    // 2. Iteratively expand hull with the farthest outside point until budget or convergence.
    while (hullVertCount < vertexBudget)
    {
        std::size_t bestIdx = pts.size();
        float maxOutsideDist = eps;
        for (std::size_t i = 0; i < pts.size(); ++i)
        {
            if (used[i])
                continue;
            float worstFaceDist = -std::numeric_limits<float>::infinity();
            for (const auto& f : faces)
            {
                if (!f.active)
                    continue;
                const float dist = Vector3f::Dot(f.normal, pts[i]) + f.d;
                if (dist > worstFaceDist)
                    worstFaceDist = dist;
            }
            if (worstFaceDist > maxOutsideDist)
            {
                maxOutsideDist = worstFaceDist;
                bestIdx = i;
            }
        }
        if (bestIdx == pts.size())
            break;

        // Collect all faces visible from pts[bestIdx] and extract directed horizon edges.
        std::vector<std::pair<std::uint32_t, std::uint32_t>> visibleEdges;
        std::size_t visibleCount = 0;
        for (auto& f : faces)
        {
            if (!f.active)
                continue;
            if (Vector3f::Dot(f.normal, pts[bestIdx]) + f.d > eps * 0.25f)
            {
                f.active = false;
                ++visibleCount;
                visibleEdges.emplace_back(f.a, f.b);
                visibleEdges.emplace_back(f.b, f.c);
                visibleEdges.emplace_back(f.c, f.a);
            }
        }
        if (visibleCount == 0)
            break;

        // Horizon edges are directed edges (u, v) whose reverse (v, u) is NOT in visibleEdges.
        std::vector<std::pair<std::uint32_t, std::uint32_t>> horizon;
        for (const auto& [u, v] : visibleEdges)
        {
            const bool shared = std::any_of(visibleEdges.begin(), visibleEdges.end(),
                [&](const auto& other) { return other.first == v && other.second == u; });
            if (!shared)
                horizon.emplace_back(u, v);
        }
        if (horizon.empty())
            break;

        bool addedAny = false;
        for (const auto& [u, v] : horizon)
        {
            HullFace nf;
            if (MakeHullFace(pts, u, v, static_cast<std::uint32_t>(bestIdx), interior, nf))
            {
                faces.push_back(nf);
                addedAny = true;
            }
        }
        if (!addedAny)
            break;
        used[bestIdx] = true;
        ++hullVertCount;
    }

    // Compact referenced vertices and indices.
    std::unordered_map<std::uint32_t, std::uint32_t> remap;
    ColliderProxy proxy;
    proxy.kind = "convex_hull";
    proxy.boxMin = {bounds.vMin.x, bounds.vMin.y, bounds.vMin.z};
    proxy.boxMax = {bounds.vMax.x, bounds.vMax.y, bounds.vMax.z};
    auto getVert = [&](std::uint32_t orig) -> std::uint32_t {
        auto [it, ins] = remap.emplace(orig, static_cast<std::uint32_t>(proxy.hullVertices.size()));
        if (ins)
            proxy.hullVertices.push_back({pts[orig].x, pts[orig].y, pts[orig].z});
        return it->second;
    };
    for (const auto& f : faces)
    {
        if (!f.active)
            continue;
        proxy.hullIndices.push_back(getVert(f.a));
        proxy.hullIndices.push_back(getVert(f.b));
        proxy.hullIndices.push_back(getVert(f.c));
    }
    if (proxy.hullVertices.size() < 4 || proxy.hullIndices.size() < 12)
        return BuildBoxFallback(bounds);
    return proxy;
}

bool ProcessSourceGeometry(const SourceAsset& source, const IngestOptions& options,
    GeometryProcessOutput& out, std::string& error)
{
    error.clear();
    out = {};

    if (source.lods.empty())
    {
        error = "SourceAsset has no mesh LODs to process.";
        return false;
    }

    // 1. Build clean welded LODs from source data.
    std::vector<WorkingLod> workingLods;
    workingLods.reserve((std::max)(source.lods.size(), options.lodRatios.size()));
    for (const auto& srcLod : source.lods)
    {
        WorkingLod wl = BuildWorkingLodFromSource(srcLod);
        if (CountTriangles(wl) > 0)
            workingLods.push_back(std::move(wl));
    }
    if (workingLods.empty())
    {
        error = "SourceAsset contains no valid triangles after cleanup.";
        return false;
    }

    // 2. Normalize pivot uniformly across all authored LODs using LOD0 bounds.
    const AABB rawBounds = ComputeVerticesBounds(workingLods.front().vertices);
    Vector3f pivotOffset = Vector3f::ZERO;
    if (IsValidAabb(rawBounds))
    {
        if (options.pivotMode == PivotMode::BottomCenter)
        {
            pivotOffset = Vector3f(
                0.5f * (rawBounds.vMin.x + rawBounds.vMax.x),
                0.5f * (rawBounds.vMin.y + rawBounds.vMax.y),
                rawBounds.vMin.z);
        }
        else if (options.pivotMode == PivotMode::Center)
        {
            pivotOffset = (rawBounds.vMin + rawBounds.vMax) * 0.5f;
        }
    }
    if (pivotOffset.LengthSQ() > 1e-12f)
    {
        for (auto& lod : workingLods)
        {
            for (auto& v : lod.vertices)
            {
                v.position[0] -= pivotOffset.x;
                v.position[1] -= pivotOffset.y;
                v.position[2] -= pivotOffset.z;
            }
        }
    }

    // 3. Auto-generate LOD1..N via meshoptimizer when source only provided LOD0.
    if (workingLods.size() == 1 && options.lodRatios.size() > 1)
    {
        const WorkingLod& lod0 = workingLods.front();
        const std::uint32_t lod0Tris = CountTriangles(lod0);
        std::uint32_t prevTris = lod0Tris;
        const std::uint32_t maxLods = (std::min)(static_cast<std::uint32_t>(options.lodRatios.size()), kAuroraMeshMaxLods);
        for (std::uint32_t lvl = 1; lvl < maxLods; ++lvl)
        {
            if (prevTris <= options.minLodTriangles)
                break;
            const float ratio = std::clamp(options.lodRatios[lvl], 0.01f, 0.95f);
            const float targetError = (lvl == 1) ? 0.02f : (lvl == 2 ? 0.05f : 0.12f);
            WorkingLod nextLod;
            if (!SimplifyLodLevel(lod0, ratio, targetError, options.minLodTriangles, nextLod))
                break;
            const std::uint32_t nextTris = CountTriangles(nextLod);
            if (nextTris == 0 || nextTris >= prevTris)
                break;
            prevTris = nextTris;
            workingLods.push_back(std::move(nextLod));
        }
    }

    // 4. Pack all LODs contiguously into AuroraMeshData.
    AuroraMeshData mesh;
    mesh.flags = kAuroraMeshFlagHasTangent;
    mesh.materialSlotCount = (std::max)(std::uint32_t{1}, static_cast<std::uint32_t>(source.materials.size()));
    mesh.bounds = ComputeVerticesBounds(workingLods.front().vertices);

    for (std::size_t lvl = 0; lvl < workingLods.size(); ++lvl)
    {
        const auto& wl = workingLods[lvl];
        const std::uint32_t vOffset = static_cast<std::uint32_t>(mesh.vertices.size());
        const std::uint32_t iOffset = static_cast<std::uint32_t>(mesh.indices.size());
        const std::uint32_t firstSub = static_cast<std::uint32_t>(mesh.subMeshes.size());

        mesh.vertices.insert(mesh.vertices.end(), wl.vertices.begin(), wl.vertices.end());

        std::uint32_t localIndexCursor = 0;
        for (const auto& sm : wl.subMeshes)
        {
            if (sm.indices.size() < 3)
                continue;
            AABB subBounds;
            for (const std::uint32_t idx : sm.indices)
            {
                if (idx < wl.vertices.size())
                    subBounds.Merge(ToVec3(wl.vertices[idx].position));
            }
            AuroraMeshSubMeshRecord rec{};
            rec.firstIndex = localIndexCursor;
            rec.indexCount = static_cast<std::uint32_t>(sm.indices.size());
            rec.materialSlot = (std::min)(sm.materialSlot, mesh.materialSlotCount - 1u);
            if (IsValidAabb(subBounds))
            {
                rec.boundsMin[0] = subBounds.vMin.x; rec.boundsMin[1] = subBounds.vMin.y; rec.boundsMin[2] = subBounds.vMin.z;
                rec.boundsMax[0] = subBounds.vMax.x; rec.boundsMax[1] = subBounds.vMax.y; rec.boundsMax[2] = subBounds.vMax.z;
            }
            mesh.subMeshes.push_back(rec);
            mesh.indices.insert(mesh.indices.end(), sm.indices.begin(), sm.indices.end());
            localIndexCursor += rec.indexCount;
        }

        const float threshold = lvl < options.lodScreenThresholds.size()
            ? options.lodScreenThresholds[lvl]
            : (0.03f / static_cast<float>(1u << (lvl - options.lodScreenThresholds.size() + 1u)));

        AuroraMeshLodRecord lodRec{};
        lodRec.firstSubMesh = firstSub;
        lodRec.subMeshCount = static_cast<std::uint32_t>(mesh.subMeshes.size()) - firstSub;
        lodRec.vertexOffset = vOffset;
        lodRec.vertexCount = static_cast<std::uint32_t>(wl.vertices.size());
        lodRec.indexOffset = iOffset;
        lodRec.indexCount = localIndexCursor;
        lodRec.screenSizeThreshold = threshold;
        lodRec.geometricError = wl.geometricError;
        mesh.lods.push_back(lodRec);

        AssetLodInfo info;
        info.level = static_cast<std::uint32_t>(lvl);
        info.triangles = localIndexCursor / 3u;
        info.screenSize = threshold;
        out.lodInfos.push_back(info);
    }

    mesh.boundingSphere = ComputeAuroraMeshBoundingSphere(workingLods.front().vertices);
    if (!ValidateAuroraMeshData(mesh, error))
        return false;

    // 5. Compute physical & bottom-open metrics from LOD0 and build collider from lowest LOD.
    ComputePhysicalAndBottomMetrics(workingLods.front(), mesh.bounds, source.category, out.metrics);

    const Vector3f dims = IsValidAabb(mesh.bounds) ? (mesh.bounds.vMax - mesh.bounds.vMin) : Vector3f::ZERO;
    const float maxHoriz = (std::max)(dims.x, dims.y);
    if (source.category == "tree" && maxHoriz > 0.05f && (dims.z / maxHoriz) > 1.8f)
        out.collider = BuildTreeCapsuleCollider(workingLods.back().vertices, mesh.bounds);
    else
        out.collider = BuildConvexHullCollider(workingLods.back().vertices, mesh.bounds, options.maxHullVertices);

    out.meshData = std::move(mesh);
    return true;
}

bool SaveColliderJson(const std::filesystem::path& path, const ColliderProxy& collider, std::string& error)
{
    error.clear();
    json doc = {
        {"schema_version", 1},
        {"kind", collider.kind},
        {"bounds_min", collider.boxMin},
        {"bounds_max", collider.boxMax},
    };
    if (collider.kind == "convex_hull")
    {
        doc["hull_vertices"] = collider.hullVertices;
        doc["hull_indices"] = collider.hullIndices;
    }
    else if (collider.kind == "capsule")
    {
        doc["radius"] = collider.capsuleRadius;
        doc["height"] = collider.capsuleHeight;
        doc["base"] = collider.capsuleBase;
    }

    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        error = "Could not open collider.json for writing: " + path.u8string();
        return false;
    }
    const std::string dumped = doc.dump(2) + "\n";
    out.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
    out.close();
    if (!out)
    {
        error = "Failed writing collider.json: " + path.u8string();
        return false;
    }
    return true;
}

} // namespace Aurora::Ingest
