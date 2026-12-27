#pragma once

#include "Math/Vector.h"
#include "Resource/GltfStaticScene.h"
#include "Scene/AABB.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aurora::MeshGen
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

struct AABB2D
{
    Vector2f vMin{1e30f, 1e30f};
    Vector2f vMax{-1e30f, -1e30f};

    AABB2D() = default;
    AABB2D(const Vector2f& lo, const Vector2f& hi) : vMin(lo), vMax(hi) {}

    void Reset()
    {
        vMin = Vector2f(1e30f, 1e30f);
        vMax = Vector2f(-1e30f, -1e30f);
    }

    bool IsValid() const
    {
        return vMin.x <= vMax.x && vMin.y <= vMax.y &&
            std::isfinite(vMin.x) && std::isfinite(vMin.y) &&
            std::isfinite(vMax.x) && std::isfinite(vMax.y);
    }

    void Merge(const Vector2f& p)
    {
        vMin.x = (std::min)(vMin.x, p.x);
        vMin.y = (std::min)(vMin.y, p.y);
        vMax.x = (std::max)(vMax.x, p.x);
        vMax.y = (std::max)(vMax.y, p.y);
    }

    void Merge(const AABB2D& o)
    {
        if (!o.IsValid())
            return;
        Merge(o.vMin);
        Merge(o.vMax);
    }

    void Expand(float pad)
    {
        if (!IsValid())
            return;
        vMin.x -= pad;
        vMin.y -= pad;
        vMax.x += pad;
        vMax.y += pad;
    }

    Vector2f Size() const
    {
        return IsValid() ? (vMax - vMin) : Vector2f::ZERO;
    }

    Vector2f Center() const
    {
        return IsValid() ? (vMin + vMax) * 0.5f : Vector2f::ZERO;
    }
};

struct ProceduralSubMesh
{
    std::string materialSlot = "default";
    std::uint32_t firstIndex = 0;
    std::uint32_t indexCount = 0;
    AABB bounds;
};

// CPU-only channels, independent of the packed GPU vertex layout.
enum MaskChannel : unsigned { AxisMask, ConvexMask, ConcaveMask, OcclusionMask, MaskCount };
inline constexpr const char* MaskNames[MaskCount] = {"axis", "convex", "concave", "occlusion"};
using VertexMasks = std::array<float, MaskCount>;

struct MeshProcessingStats
{
    std::size_t beveledEdges = 0, simplifyInput = 0, simplifyOutput = 0;
    std::size_t refineInput = 0, refineOutput = 0;
    std::size_t retriangulated = 0, edgeFlips = 0, movedVertices = 0;
    std::size_t thinBefore = 0, thinAfter = 0;
    std::size_t simplifyTarget = 0, qualityRetries = 0, retainedSlots = 0;
    float minAngleBefore = 180, minAngleAfter = 180, maxDisplacement = 0;
    float bevelWidth = 0, simplifyError = 0;
    unsigned channels = 0;
    void Merge(const MeshProcessingStats& other)
    {
        beveledEdges += other.beveledEdges;
        if (other.bevelWidth > 0 && (bevelWidth == 0 || other.bevelWidth < bevelWidth))
            bevelWidth = other.bevelWidth;
        refineInput += other.refineInput;
        refineOutput += other.refineOutput;
        retriangulated += other.retriangulated;
        edgeFlips += other.edgeFlips;
        movedVertices += other.movedVertices;
        thinBefore += other.thinBefore;
        thinAfter += other.thinAfter;
        minAngleBefore = (std::min)(minAngleBefore, other.minAngleBefore);
        minAngleAfter = (std::min)(minAngleAfter, other.minAngleAfter);
        maxDisplacement = (std::max)(maxDisplacement, other.maxDisplacement);
        simplifyTarget += other.simplifyTarget;
        qualityRetries += other.qualityRetries;
        retainedSlots += other.retainedSlots;
        simplifyInput += other.simplifyInput;
        simplifyOutput += other.simplifyOutput;
        simplifyError = (std::max)(simplifyError, other.simplifyError);
        channels |= other.channels;
    }
};

struct ProceduralModelData
{
    std::vector<GltfStaticVertex> vertices;
    std::vector<VertexMasks> masks;
    MeshProcessingStats processing;
    std::vector<std::uint32_t> indices;
    std::vector<ProceduralSubMesh> subMeshes;
    AABB bounds;
    std::uint64_t degenerateRemoved = 0;
    double evalTimeMs = 0.0;
};

struct MeshEvalBudget
{
    std::size_t maxNodes = 256;
    std::size_t maxVertices = 250000;
    std::size_t maxTriangles = 500000;
    std::uint32_t maxVoxelAxis = 128;
    std::size_t maxActiveCells = 500000;
    std::uint32_t maxHeightfieldAxis = 512;
    std::uint32_t maxArrayCopies = 4096;
};

struct SdfSample
{
    float dist = 1e6f;
    std::uint16_t matId = 0;
};

class MaterialSlotTable
{
public:
    MaterialSlotTable()
    {
        names_.push_back("default");
        lookup_.emplace("default", static_cast<std::uint16_t>(0));
    }

    std::uint16_t Intern(const std::string& slotName)
    {
        const std::string key = slotName.empty() ? std::string("default") : slotName;
        if (const auto it = lookup_.find(key); it != lookup_.end())
            return it->second;
        if (names_.size() >= 65535u)
            return 0;
        const auto id = static_cast<std::uint16_t>(names_.size());
        names_.push_back(key);
        lookup_.emplace(key, id);
        return id;
    }

    const std::string& NameOf(std::uint16_t id) const
    {
        if (id < names_.size())
            return names_[id];
        return names_[0];
    }

    std::size_t Size() const { return names_.size(); }
    const std::vector<std::string>& Names() const { return names_; }

private:
    std::vector<std::string> names_;
    std::unordered_map<std::string, std::uint16_t> lookup_;
};

// Raw triangle list representation used internally between MeshGen stages prior to FinalizeMesh.
struct RawTriangleMesh
{
    struct Tri
    {
        std::array<std::uint32_t, 3> idx{};
        std::uint16_t matId = 0;
    };

    std::vector<Vector3f> positions;
    std::vector<Vector3f> normals; // Optional per-vertex normal hints (may be zero)
    std::vector<Vector2f> uvs;
    std::vector<VertexMasks> masks;
    MeshProcessingStats processing;
    std::vector<Tri> triangles;
    MaterialSlotTable materials;

    void Clear()
    {
        positions.clear();
        normals.clear();
        uvs.clear();
        masks.clear();
        processing = {};
        triangles.clear();
        materials = MaterialSlotTable{};
    }
};

inline float ClampFinite(float v, float fallback = 0.0f)
{
    return std::isfinite(v) ? v : fallback;
}

inline float SmoothMin(float a, float b, float k, float* outH = nullptr)
{
    if (k <= 1e-6f)
    {
        if (outH)
            *outH = (a <= b) ? 1.0f : 0.0f;
        return (std::min)(a, b);
    }
    const float h = std::clamp(0.5f + 0.5f * (b - a) / k, 0.0f, 1.0f);
    if (outH)
        *outH = h;
    return b * (1.0f - h) + a * h - k * h * (1.0f - h);
}

inline float SmoothMax(float a, float b, float k, float* outH = nullptr)
{
    float h = 0.0f;
    const float res = -SmoothMin(-a, -b, k, &h);
    if (outH)
        *outH = h;
    return res;
}

inline SdfSample UnionSample(const SdfSample& a, const SdfSample& b)
{
    return (a.dist <= b.dist) ? a : b;
}

inline SdfSample SmoothUnionSample(const SdfSample& a, const SdfSample& b, float k)
{
    float h = 0.0f;
    const float d = SmoothMin(a.dist, b.dist, k, &h);
    return {d, h >= 0.5f ? a.matId : b.matId};
}

inline SdfSample SubtractSample(const SdfSample& a, const SdfSample& b)
{
    const float nb = -b.dist;
    if (a.dist >= nb)
        return a;
    return {nb, b.matId != 0 ? b.matId : a.matId};
}

inline SdfSample SmoothSubtractSample(const SdfSample& a, const SdfSample& b, float k)
{
    float h = 0.0f;
    const float d = SmoothMax(a.dist, -b.dist, k, &h);
    const std::uint16_t mat = (h >= 0.5f || b.matId == 0) ? a.matId : b.matId;
    return {d, mat};
}

inline SdfSample IntersectSample(const SdfSample& a, const SdfSample& b)
{
    return (a.dist >= b.dist) ? a : b;
}

inline SdfSample SmoothIntersectSample(const SdfSample& a, const SdfSample& b, float k)
{
    float h = 0.0f;
    const float d = SmoothMax(a.dist, b.dist, k, &h);
    return {d, h >= 0.5f ? a.matId : b.matId};
}

inline bool IsValidAabb3(const AABB& b)
{
    return b.vMin.x <= b.vMax.x && b.vMin.y <= b.vMax.y && b.vMin.z <= b.vMax.z &&
        std::isfinite(b.vMin.x) && std::isfinite(b.vMin.y) && std::isfinite(b.vMin.z) &&
        std::isfinite(b.vMax.x) && std::isfinite(b.vMax.y) && std::isfinite(b.vMax.z);
}

inline AABB ExpandAabb3(const AABB& b, float pad)
{
    if (!IsValidAabb3(b))
        return b;
    return AABB(
        Vector3f(b.vMin.x - pad, b.vMin.y - pad, b.vMin.z - pad),
        Vector3f(b.vMax.x + pad, b.vMax.y + pad, b.vMax.z + pad));
}

} // namespace Aurora::MeshGen
