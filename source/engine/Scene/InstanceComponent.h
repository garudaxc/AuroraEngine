#pragma once

#include "Math/Matrix.h"
#include "Math/Quaternion.h"
#include "Math/Vector.h"
#include "Scene/AABB.h"
#include "Scene/SceneComponent.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{
class ProceduralBuild;

enum class InstanceDistributionMode : std::uint8_t
{
    Explicit = 0,
    Grid = 1,
    Radial = 2,
    ScatterBox = 3,
    ScatterDisk = 4,
    Path = 5,
};

enum class InstancePivotAlign : std::uint8_t
{
    None = 0,
    Bottom = 1,
    Top = 2,
};

enum class InstanceColorMode : std::uint8_t
{
    None = 0,
    TintRange = 1,
    HsvJitter = 2,
};

struct InstanceRecord
{
    Vector3f position = Vector3f::ZERO;
    Quaternionf rotation = Quaternionf::IDENTITY;
    Vector3f scale = Vector3f::ONE;
    // Per-instance sRGB-like RGBA multiplier [0, 1] (converted to linear when packed for GPU).
    Vector4f colorTint{1.0f, 1.0f, 1.0f, 1.0f};
};

// Compact 64-byte (single cache-line) per-instance GPU payload uploaded to vertex slot 1.
// Row-vector convention: localMatrix = S * R * T with translation in row 4 (_41, _42, _43).
// Packing columns into row0/row1/row2 allows shader evaluation via dot(float4(pos, 1), rowK).
struct alignas(16) GpuInstanceData
{
    float row0[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    float row1[4] = {0.0f, 1.0f, 0.0f, 0.0f};
    float row2[4] = {0.0f, 0.0f, 1.0f, 0.0f};
    float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};
static_assert(sizeof(GpuInstanceData) == 64, "GpuInstanceData must remain 64 bytes.");

GpuInstanceData PackGpuInstanceData(const InstanceRecord& record);
Matrix4f BuildInstanceLocalMatrix(const InstanceRecord& record);

class InstanceComponent final : public SceneComponent
{
public:
    static constexpr std::uint32_t kMaxInstances = 1000000u;

    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;
    nlohmann::json SerializeSource() const override;
    bool Deserialize(const nlohmann::json& data, std::string& error) override;

    // Distribution mode & deterministic PRNG parameters
    InstanceDistributionMode mode_ = InstanceDistributionMode::Grid;
    std::uint64_t seed_ = 1337ull;
    std::uint64_t streamId_ = 0ull;
    std::uint32_t count_ = 16u;

    // Grid distribution parameters
    std::uint32_t gridX_ = 4u;
    std::uint32_t gridY_ = 4u;
    std::uint32_t gridZ_ = 1u;
    Vector3f gridSpacing_{2.0f, 2.0f, 2.0f};
    bool centered_ = true;

    // Scatter / Radial / Path geometry parameters
    Vector3f boxExtents_{10.0f, 10.0f, 0.0f};
    float innerRadius_ = 0.0f;
    float outerRadius_ = 8.0f;
    float startAngleDeg_ = 0.0f;
    float sweepDeg_ = 360.0f;
    std::uint32_t radialRings_ = 1u;
    float spiralTurns_ = 0.0f;
    Vector2f heightRange_{0.0f, 0.0f};
    std::vector<Vector3f> pathPoints_;
    float lateralSpread_ = 0.0f;
    bool alignToDirection_ = false;

    // Anti-overlap & natural clustering
    float minDistance_ = 0.0f;
    std::uint32_t maxPlacementAttempts_ = 16u;
    std::uint32_t clusterCount_ = 0u;
    float clusterRadius_ = 2.0f;

    // Procedural variation (each dimension uses an independent forked PCG32 substream)
    float keepProbability_ = 1.0f;
    Vector3f positionJitter_ = Vector3f::ZERO;
    Vector3f rotationMinDeg_ = Vector3f::ZERO;
    Vector3f rotationMaxDeg_ = Vector3f::ZERO;
    bool uniformScale_ = true;
    Vector3f scaleMin_ = Vector3f::ONE;
    Vector3f scaleMax_ = Vector3f::ONE;
    float scaleFalloff_ = 0.0f;
    InstancePivotAlign pivotAlign_ = InstancePivotAlign::None;

    // Per-instance color variation
    InstanceColorMode colorMode_ = InstanceColorMode::None;
    Vector4f colorTintA_{1.0f, 1.0f, 1.0f, 1.0f};
    Vector4f colorTintB_{1.0f, 1.0f, 1.0f, 1.0f};
    Vector3f hsvJitter_{0.05f, 0.1f, 0.1f};

    // Explicit instances (used directly when mode_ == Explicit, or populated via bake_to_explicit)
    std::vector<InstanceRecord> explicitInstances_;

    // Dirty & regeneration API
    void MarkDirty();
    void Regenerate();
    bool EnsureGenerated(const AABB& prototypeLocalBounds = AABB()) const;

    const std::vector<InstanceRecord>& Instances() const;
    const std::vector<GpuInstanceData>& GpuData() const;
    std::uint32_t InstanceCount() const;
    std::uint32_t RejectedCount() const;
    std::uint64_t GenerationRevision() const;
    // Runtime cache identity. Unlike GenerationRevision(), this cannot repeat
    // when undo, redo or loading replaces a component under the same node ID.
    std::uint64_t GenerationToken() const;
    AABB LocalBounds() const;

    void SetExplicitInstances(std::vector<InstanceRecord> records, nlohmann::json surfaceRule = nullptr);
    void AppendExplicitInstances(const std::vector<InstanceRecord>& records);
    void ClearExplicitInstances();
    void BakeToExplicit(const AABB& prototypeLocalBounds = AABB());

private:
    friend bool RestoreSurfaceDistributions(Scene&, std::string&, ProceduralBuild*);
    // Rule-backed placements share the explicit draw path. Only their recipe
    // is serialized. Any explicit edit detaches the recipe.
    nlohmann::json surfaceRule_;
    static bool IsValidAabb(const AABB& b);
    static bool SameAabb(const AABB& a, const AABB& b);
    void RebuildInternal(const AABB& prototypeLocalBounds) const;

    mutable bool dirty_ = true;
    mutable AABB lastProtoBounds_;
    mutable std::uint64_t generationRevision_ = 0;
    mutable std::uint64_t generationToken_ = 0;
    mutable std::uint32_t rejectedCount_ = 0;
    mutable AABB localBounds_;
    mutable std::vector<InstanceRecord> generatedInstances_;
    mutable std::vector<GpuInstanceData> gpuData_;
};

// Resolve after named mesh definitions and any prepared CPU geometry exist.
bool RestoreSurfaceDistributions(Scene& scene, std::string& error, ProceduralBuild* build = nullptr);

const EnumDesc& GetInstanceDistributionModeEnum();
const EnumDesc& GetInstancePivotAlignEnum();
const EnumDesc& GetInstanceColorModeEnum();

} // namespace Aurora
