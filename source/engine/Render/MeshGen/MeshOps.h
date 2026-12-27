#pragma once

#include "Render/MeshGen/MeshGenTypes.h"
#include "Scene/Transform.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Aurora::MeshGen
{

enum class PivotAlign : std::uint8_t
{
    None = 0,
    Center,
    Bottom,
    Top,
};

enum class UvMapMode : std::uint8_t
{
    TriplanarBox = 0,
    Planar,
    Cylindrical,
    Spherical,
    UvTransform,
};

enum class MeshArrayMode : std::uint8_t
{
    Linear = 0,
    Radial,
    Grid,
};

struct MeshArrayParams
{
    MeshArrayMode mode = MeshArrayMode::Linear;
    std::uint32_t count = 3;
    Vector3f start = Vector3f::ZERO;
    Vector3f step{1.0f, 0.0f, 0.0f};
    std::uint32_t columns = 3;
    std::uint32_t rows = 3;
    Vector2f spacing{1.0f, 1.0f};
    Vector3f center = Vector3f::ZERO;
    float radius = 2.0f;
    float startAngleDeg = 0.0f;
    float sweepDeg = 360.0f;
    bool align = true;
};

struct MeshScatterParams
{
    std::uint32_t count = 16;
    std::uint64_t seed = 42;
    bool alignNormal = true;
    float maxSlopeDeg = 180.0f;
    float minDistance = 0.0f;
    Vector2f yawRangeDeg{0.0f, 360.0f};
    Vector2f scaleRange{0.8f, 1.2f};
    float offsetAlongNormal = 0.0f;
};

struct MeshScatterStats
{
    std::uint32_t requested = 0;
    std::uint32_t placed = 0;
    std::uint32_t rejected = 0; // Requested copies left unplaced after all retries.
    std::uint32_t attempts = 0;
    std::uint32_t distanceRejected = 0; // Attempts, not copies.
    std::uint32_t slopeRejectedTriangles = 0;
    std::uint32_t eligibleTriangles = 0;
};

struct UvMapParams
{
    UvMapMode mode = UvMapMode::TriplanarBox;
    int axis = 2; // 0=X, 1=Y, 2=Z
    float worldScale = 1.0f;
    Vector2f scale{1.0f, 1.0f};
    Vector2f offset{0.0f, 0.0f};
    float rotateDeg = 0.0f;
};

bool MergeRawMeshes(const std::vector<RawTriangleMesh>& inputs,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error);

bool TransformRawMesh(RawTriangleMesh& mesh,
    const Vector3f& translate,
    const Vector3f& eulerDeg,
    const Vector3f& scale,
    PivotAlign pivot);

bool BuildMeshArray(const RawTriangleMesh& source,
    const MeshArrayParams& params,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error);

// Shared by baked geometry and instanced rendering. No geometry is duplicated here.
bool SampleMeshScatter(const RawTriangleMesh& target,
    const MeshScatterParams& params,
    const MeshEvalBudget& budget,
    std::vector<Transform>& outTransforms,
    MeshScatterStats& stats,
    std::string& error);

bool BuildMeshScatter(const RawTriangleMesh& target,
    const RawTriangleMesh& instance,
    const MeshScatterParams& params,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error);

enum class DeformMode
{
    Bend,
    Twist,
    Taper,
    Noise,
    Mask
};

struct DeformParams
{
    DeformMode mode;
    int axis = 2;
    float strength = 0.0f;
    float frequency = 1.0f;
    Vector2f range{0, 1};
    std::uint64_t seed = 0;
};
bool DeformRawMesh(RawTriangleMesh& mesh, const DeformParams& params, std::string& error);

void SmoothRawMeshTaubin(RawTriangleMesh& mesh, int iterations = 4, float lambda = 0.5f, float mu = -0.53f);

void ApplyUvMapRaw(RawTriangleMesh& mesh, const UvMapParams& params);

void AssignMaterialRaw(RawTriangleMesh& mesh, const std::string& newSlot, const std::string& fromSlot = {});

// Splits crease edges, removes degenerate triangles, packs SubMeshes by material slot,
// computes area-weighted normals & tangents (with orthogonal fallback), and updates bounds.
bool FinalizeMesh(const RawTriangleMesh& raw,
    float creaseAngleDeg,
    const MeshEvalBudget& budget,
    ProceduralModelData& outModel,
    std::string& error);

} // namespace Aurora::MeshGen
