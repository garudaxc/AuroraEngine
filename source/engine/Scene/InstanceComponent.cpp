#include "Scene/InstanceComponent.h"
#include "Core/DeterministicRandom.h"
#include "Render/RHI/RenderProfile.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include "Scene/SceneNode.h"
#include "Scene/Procedural/SurfaceDistribution.h"
#include "Scene/Transform.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace Aurora
{
namespace
{

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

// A constructor's arguments have no prescribed evaluation order. Consume each
// seeded stream in Android's XYZ order, preserving the established MSVC desktop
// layouts (ZYX). A constant axis must not consume a random number.
template<class X, class Y, class Z>
Vector3f SampleAxes(X x, Y y, Z z)
{
#if defined(_WIN32)
    if (!IsMobileRender())
    {
        const float vz = z();
        const float vy = y();
        return {x(), vy, vz};
    }
#endif
    return {x(), y(), z()};
}

Vector3f SampleRange(DeterministicRng& rng, const Vector3f& low, const Vector3f& high)
{
    return SampleAxes([&] { return rng.RangeFloat(low.x, high.x); },
                      [&] { return rng.RangeFloat(low.y, high.y); },
                      [&] { return rng.RangeFloat(low.z, high.z); });
}

float SrgbToLinear(float c)
{
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

void RgbToHsv(float r, float g, float b, float& h, float& s, float& v)
{
    const float maxC = (std::max)({r, g, b});
    const float minC = (std::min)({r, g, b});
    const float delta = maxC - minC;
    v = maxC;
    s = maxC > 1e-6f ? (delta / maxC) : 0.0f;
    if (delta <= 1e-6f)
    {
        h = 0.0f;
        return;
    }
    if (maxC == r)
        h = std::fmod((g - b) / delta, 6.0f) / 6.0f;
    else if (maxC == g)
        h = (((b - r) / delta) + 2.0f) / 6.0f;
    else
        h = (((r - g) / delta) + 4.0f) / 6.0f;
    if (h < 0.0f)
        h += 1.0f;
}

void HsvToRgb(float h, float s, float v, float& r, float& g, float& b)
{
    h = h - std::floor(h);
    s = std::clamp(s, 0.0f, 1.0f);
    v = std::clamp(v, 0.0f, 1.0f);
    const float c = v * s;
    const float hp = h * 6.0f;
    const float x = c * (1.0f - std::fabs(std::fmod(hp, 2.0f) - 1.0f));
    const float m = v - c;
    float r1 = 0.0f, g1 = 0.0f, b1 = 0.0f;
    if (hp < 1.0f)      { r1 = c; g1 = x; b1 = 0.0f; }
    else if (hp < 2.0f) { r1 = x; g1 = c; b1 = 0.0f; }
    else if (hp < 3.0f) { r1 = 0.0f; g1 = c; b1 = x; }
    else if (hp < 4.0f) { r1 = 0.0f; g1 = x; b1 = c; }
    else if (hp < 5.0f) { r1 = x; g1 = 0.0f; b1 = c; }
    else                { r1 = c; g1 = 0.0f; b1 = x; }
    r = r1 + m;
    g = g1 + m;
    b = b1 + m;
}

AABB TransformAabbByMatrix(const AABB& local, const Matrix4f& m)
{
    AABB result;
    if (local.vMin.x > local.vMax.x || local.vMin.y > local.vMax.y || local.vMin.z > local.vMax.z)
        return result;
    for (unsigned corner = 0; corner < 8u; ++corner)
    {
        const Vector3f p(
            (corner & 1u) ? local.vMax.x : local.vMin.x,
            (corner & 2u) ? local.vMax.y : local.vMin.y,
            (corner & 4u) ? local.vMax.z : local.vMin.z);
        result.Merge(p * m);
    }
    return result;
}

// Spatial hash grid for O(N) deterministic minimum-distance rejection sampling.
struct SpatialHashGrid
{
    struct CellKey
    {
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t z = 0;
        bool operator==(const CellKey& rhs) const noexcept
        {
            return x == rhs.x && y == rhs.y && z == rhs.z;
        }
    };
    struct CellHash
    {
        std::size_t operator()(const CellKey& k) const noexcept
        {
            const std::uint64_t h1 = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.x)) * 73856093ull;
            const std::uint64_t h2 = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.y)) * 19349663ull;
            const std::uint64_t h3 = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.z)) * 83492791ull;
            return static_cast<std::size_t>(h1 ^ h2 ^ h3);
        }
    };

    float cellSize = 1.0f;
    float minDistSq = 0.0f;
    bool is2D = false;
    std::vector<Vector3f> points;
    std::unordered_map<CellKey, std::vector<std::uint32_t>, CellHash> cells;

    void Init(float minDistance, bool flatZ, std::size_t reserveCount)
    {
        cellSize = (std::max)(minDistance, 1e-4f);
        minDistSq = minDistance * minDistance;
        is2D = flatZ;
        points.clear();
        points.reserve(reserveCount);
        cells.clear();
    }

    CellKey CellOf(const Vector3f& p) const
    {
        return CellKey{
            static_cast<std::int32_t>(std::floor(p.x / cellSize)),
            static_cast<std::int32_t>(std::floor(p.y / cellSize)),
            is2D ? 0 : static_cast<std::int32_t>(std::floor(p.z / cellSize))
        };
    }

    bool Fits(const Vector3f& candidate) const
    {
        const CellKey base = CellOf(candidate);
        const int zRange = is2D ? 0 : 1;
        for (int dz = -zRange; dz <= zRange; ++dz)
        {
            for (int dy = -1; dy <= 1; ++dy)
            {
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const auto it = cells.find(CellKey{base.x + dx, base.y + dy, base.z + dz});
                    if (it == cells.end())
                        continue;
                    for (std::uint32_t idx : it->second)
                    {
                        const Vector3f d = candidate - points[idx];
                        if (d.LengthSQ() < minDistSq)
                            return false;
                    }
                }
            }
        }
        return true;
    }

    void Insert(const Vector3f& p)
    {
        const std::uint32_t idx = static_cast<std::uint32_t>(points.size());
        points.push_back(p);
        cells[CellOf(p)].push_back(idx);
    }
};

struct CandidatePlacement
{
    Vector3f position = Vector3f::ZERO;
    float baseYawDeg = 0.0f;
    bool hasBaseYaw = false;
    float radialFactor = 0.0f; // [0, 1] normalized distance from distribution center for scale falloff
};

nlohmann::json SerializeInstanceRecord(const InstanceRecord& r)
{
    Transform t;
    t.SetTranslation(r.position);
    t.SetRotation(r.rotation);
    t.SetScale(r.scale);
    const Vector3f euler = t.GetEulerDegrees();
    return nlohmann::json{
        {"position", nlohmann::json::array({r.position.x, r.position.y, r.position.z})},
        {"rotation_euler_deg", nlohmann::json::array({euler.x, euler.y, euler.z})},
        {"rotation_quat", nlohmann::json::array({r.rotation.w, r.rotation.x, r.rotation.y, r.rotation.z})},
        {"scale", nlohmann::json::array({r.scale.x, r.scale.y, r.scale.z})},
        {"color_tint", nlohmann::json::array({r.colorTint.x, r.colorTint.y, r.colorTint.z, r.colorTint.w})},
    };
}

bool ParseInstanceRecord(const nlohmann::json& j, InstanceRecord& out, std::string& error)
{
    if (!j.is_object())
    {
        error = "Instance record must be a JSON object.";
        return false;
    }
    InstanceRecord rec;
    if (j.contains("position"))
    {
        if (!ReflectionDetail::ParseVec3(j["position"], rec.position, std::nullopt, std::nullopt, error))
        {
            error = "position: " + error;
            return false;
        }
    }
    if (j.contains("rotation_quat"))
    {
        if (!ReflectionDetail::ParseQuat(j["rotation_quat"], rec.rotation, error))
        {
            error = "rotation_quat: " + error;
            return false;
        }
    }
    else if (j.contains("rotation_euler_deg"))
    {
        Vector3f euler;
        if (!ReflectionDetail::ParseVec3(j["rotation_euler_deg"], euler, std::nullopt, std::nullopt, error))
        {
            error = "rotation_euler_deg: " + error;
            return false;
        }
        Transform t;
        t.SetEulerDegrees(euler);
        rec.rotation = t.GetRotation();
    }
    if (j.contains("scale"))
    {
        if (j["scale"].is_number())
        {
            double s = 1.0;
            if (!ReflectionDetail::ParseDouble(j["scale"], s, 0.0001, 10000.0, error))
            {
                error = "scale: " + error;
                return false;
            }
            const float sf = static_cast<float>(s);
            rec.scale = Vector3f(sf, sf, sf);
        }
        else if (!ReflectionDetail::ParseVec3(j["scale"], rec.scale, 0.0001, 10000.0, error))
        {
            error = "scale: " + error;
            return false;
        }
    }
    if (j.contains("color_tint"))
    {
        if (j["color_tint"].is_array() && j["color_tint"].size() == 3)
        {
            Vector3f rgb;
            if (!ReflectionDetail::ParseVec3(j["color_tint"], rgb, 0.0, 10.0, error))
            {
                error = "color_tint: " + error;
                return false;
            }
            rec.colorTint = Vector4f(rgb.x, rgb.y, rgb.z, 1.0f);
        }
        else if (!ReflectionDetail::ParseVec4(j["color_tint"], rec.colorTint, 0.0, 10.0, error))
        {
            error = "color_tint: " + error;
            return false;
        }
    }
    out = rec;
    return true;
}

bool ParseInstanceRecordList(const nlohmann::json& j, std::vector<InstanceRecord>& out, std::string& error)
{
    if (!j.is_array())
    {
        error = "Expected array of instance records.";
        return false;
    }
    if (j.size() > InstanceComponent::kMaxInstances)
    {
        error = "Instance list exceeds maximum of " + std::to_string(InstanceComponent::kMaxInstances) + ".";
        return false;
    }
    std::vector<InstanceRecord> parsed;
    parsed.reserve(j.size());
    for (std::size_t i = 0; i < j.size(); ++i)
    {
        InstanceRecord rec;
        if (!ParseInstanceRecord(j[i], rec, error))
        {
            error = "Instance " + std::to_string(i) + ": " + error;
            return false;
        }
        parsed.push_back(rec);
    }
    out = std::move(parsed);
    return true;
}

} // namespace

bool SurfaceDistribution::ApplyOverrides(const nlohmann::json& overrides, std::string& error)
{
    if (!overrides.is_object())
    {
        error = "Scatter overrides must be an object.";
        return false;
    }
    for (const auto& item : overrides.items())
    {
        if ((item.key() != "remove" && item.key() != "replace" && item.key() != "add") ||
            !item.value().is_array() || item.value().size() > InstanceComponent::kMaxInstances)
        {
            error = "Expected remove, replace or add arrays in scatter overrides.";
            return false;
        }
    }
    if (overrides.empty())
        return true;

    const auto record = [&](const nlohmann::json& patch, bool replacement, InstanceRecord& dst) {
        if (!patch.is_object() || patch.size() <= (replacement ? 1u : 0u) ||
            (patch.contains("rotation_quat") && patch.contains("rotation_euler_deg")))
        {
            error = "Expected a scatter record with at most one rotation.";
            return false;
        }
        for (const auto& field : patch.items())
        {
            const auto& key = field.key();
            if (key != "position" && key != "scale" && key != "color_tint" && key != "rotation_quat" &&
                key != "rotation_euler_deg" && !(replacement && key == "index"))
            {
                error = "Unknown scatter override field: " + key;
                return false;
            }
        }
        InstanceRecord parsed;
        if (!ParseInstanceRecord(patch, parsed, error))
            return false;
        if (patch.contains("position")) dst.position = parsed.position;
        if (patch.contains("scale")) dst.scale = parsed.scale;
        if (patch.contains("color_tint")) dst.colorTint = parsed.colorTint;
        if (patch.contains("rotation_quat") || patch.contains("rotation_euler_deg")) dst.rotation = parsed.rotation;
        return true;
    };

    enum Edit : unsigned char { Unchanged, Removed, Replaced };
    std::vector<Edit> edits(records.size(), Unchanged);
    for (const auto edit : {Removed, Replaced})
    {
        const auto list = overrides.find(edit == Removed ? "remove" : "replace");
        if (list == overrides.end()) continue;
        for (const auto& patch : *list)
        {
            std::uint64_t index = 0;
            if ((edit == Replaced && !patch.contains("index")) ||
                !ReflectionDetail::ParseUInt64(edit == Removed ? patch : patch.at("index"), index, 0,
                    std::nullopt, error) || index >= records.size() || edits[index] != Unchanged)
            {
                error = "Scatter override requires a unique, valid index in the original placements.";
                return false;
            }
            edits[index] = edit;
            if (edit == Replaced && !record(patch, true, records[index])) return false;
        }
    }
    std::size_t n = 0;
    for (std::size_t i = 0; i < records.size(); ++i)
        if (edits[i] != Removed) records[n++] = records[i];
    records.resize(n);
    if (const auto additions = overrides.find("add"); additions != overrides.end())
    {
        if (additions->size() > InstanceComponent::kMaxInstances - n)
        {
            error = "Too many scatter instances after overrides.";
            return false;
        }
        for (const auto& patch : *additions)
            if (!record(patch, false, records.emplace_back())) return false;
    }
    return true;
}

const EnumDesc& GetInstanceDistributionModeEnum()
{
    static const EnumDesc desc{"InstanceDistributionMode", {
        {"explicit", static_cast<std::int64_t>(InstanceDistributionMode::Explicit)},
        {"grid", static_cast<std::int64_t>(InstanceDistributionMode::Grid)},
        {"radial", static_cast<std::int64_t>(InstanceDistributionMode::Radial)},
        {"scatter_box", static_cast<std::int64_t>(InstanceDistributionMode::ScatterBox)},
        {"scatter_disk", static_cast<std::int64_t>(InstanceDistributionMode::ScatterDisk)},
        {"path", static_cast<std::int64_t>(InstanceDistributionMode::Path)},
    }};
    return desc;
}

const EnumDesc& GetInstancePivotAlignEnum()
{
    static const EnumDesc desc{"InstancePivotAlign", {
        {"none", static_cast<std::int64_t>(InstancePivotAlign::None)},
        {"bottom", static_cast<std::int64_t>(InstancePivotAlign::Bottom)},
        {"top", static_cast<std::int64_t>(InstancePivotAlign::Top)},
    }};
    return desc;
}

const EnumDesc& GetInstanceColorModeEnum()
{
    static const EnumDesc desc{"InstanceColorMode", {
        {"none", static_cast<std::int64_t>(InstanceColorMode::None)},
        {"tint_range", static_cast<std::int64_t>(InstanceColorMode::TintRange)},
        {"hsv_jitter", static_cast<std::int64_t>(InstanceColorMode::HsvJitter)},
    }};
    return desc;
}

Matrix4f BuildInstanceLocalMatrix(const InstanceRecord& record)
{
    Transform t;
    t.SetTranslation(record.position);
    t.SetRotation(record.rotation);
    t.SetScale(record.scale);
    return t.GetMatrix();
}

GpuInstanceData PackGpuInstanceData(const InstanceRecord& record)
{
    const Matrix4f m = BuildInstanceLocalMatrix(record);
    GpuInstanceData gpu{};
    // Store matrix columns as float4 rows so shader dot(float4(pos, 1), rowK) yields (pos * m)[K].
    gpu.row0[0] = m._11; gpu.row0[1] = m._21; gpu.row0[2] = m._31; gpu.row0[3] = m._41;
    gpu.row1[0] = m._12; gpu.row1[1] = m._22; gpu.row1[2] = m._32; gpu.row1[3] = m._42;
    gpu.row2[0] = m._13; gpu.row2[1] = m._23; gpu.row2[2] = m._33; gpu.row2[3] = m._43;
    gpu.color[0] = SrgbToLinear(record.colorTint.x);
    gpu.color[1] = SrgbToLinear(record.colorTint.y);
    gpu.color[2] = SrgbToLinear(record.colorTint.z);
    gpu.color[3] = std::clamp(record.colorTint.w, 0.0f, 1.0f);
    return gpu;
}

bool InstanceComponent::IsValidAabb(const AABB& b)
{
    return b.vMin.x <= b.vMax.x && b.vMin.y <= b.vMax.y && b.vMin.z <= b.vMax.z;
}

bool InstanceComponent::SameAabb(const AABB& a, const AABB& b)
{
    const bool va = IsValidAabb(a);
    const bool vb = IsValidAabb(b);
    if (va != vb)
        return false;
    if (!va)
        return true;
    constexpr float eps = 1e-5f;
    return std::fabs(a.vMin.x - b.vMin.x) <= eps &&
           std::fabs(a.vMin.y - b.vMin.y) <= eps &&
           std::fabs(a.vMin.z - b.vMin.z) <= eps &&
           std::fabs(a.vMax.x - b.vMax.x) <= eps &&
           std::fabs(a.vMax.y - b.vMax.y) <= eps &&
           std::fabs(a.vMax.z - b.vMax.z) <= eps;
}

void InstanceComponent::MarkDirty()
{
    dirty_ = true;
    if (Scene* scene = OwnerScene())
    {
        if (Owner())
            scene->MarkSpatialDirty(Owner()->Id());
    }
}

void InstanceComponent::Regenerate()
{
    MarkDirty();
    AABB protoBounds;
    if (Owner())
    {
        if (const auto* model = Owner()->GetComponent<ModelComponent>())
            protoBounds = model->LocalBounds();
    }
    EnsureGenerated(protoBounds);
}

bool InstanceComponent::EnsureGenerated(const AABB& prototypeLocalBounds) const
{
    AABB effectiveProto = prototypeLocalBounds;
    if (!IsValidAabb(effectiveProto) && Owner())
    {
        if (const auto* model = Owner()->GetComponent<ModelComponent>())
            effectiveProto = model->LocalBounds();
    }

    if (!dirty_ && SameAabb(effectiveProto, lastProtoBounds_))
        return false;

    RebuildInternal(effectiveProto);
    return true;
}

void InstanceComponent::RebuildInternal(const AABB& prototypeLocalBounds) const
{
    generatedInstances_.clear();
    gpuData_.clear();
    localBounds_.Reset();
    rejectedCount_ = 0u;
    lastProtoBounds_ = prototypeLocalBounds;
    dirty_ = false;
    ++generationRevision_;
    static std::atomic<std::uint64_t> nextToken{1};
    generationToken_ = nextToken.fetch_add(1, std::memory_order_relaxed);

    const bool hasProtoBounds = IsValidAabb(prototypeLocalBounds);

    if (mode_ == InstanceDistributionMode::Explicit)
    {
        const std::size_t n = (std::min)(explicitInstances_.size(), static_cast<std::size_t>(kMaxInstances));
        generatedInstances_.assign(explicitInstances_.begin(), explicitInstances_.begin() + n);
        gpuData_.reserve(n);
        for (const auto& rec : generatedInstances_)
        {
            const Matrix4f m = BuildInstanceLocalMatrix(rec);
            gpuData_.push_back(PackGpuInstanceData(rec));
            if (hasProtoBounds)
                localBounds_.Merge(TransformAabbByMatrix(prototypeLocalBounds, m));
            else
                localBounds_.Merge(rec.position);
        }
        return;
    }

    const DeterministicRng rootRng(seed_, streamId_);
    DeterministicRng posRng = rootRng.Fork("position");
    DeterministicRng keepRng = rootRng.Fork("keep");
    DeterministicRng jitterRng = rootRng.Fork("jitter");
    DeterministicRng rotRng = rootRng.Fork("rotation");
    DeterministicRng scaleRng = rootRng.Fork("scale");
    DeterministicRng colorRng = rootRng.Fork("color");
    DeterministicRng clusterRng = rootRng.Fork("cluster");

    std::vector<CandidatePlacement> candidates;

    if (mode_ == InstanceDistributionMode::Grid)
    {
        const std::uint32_t gx = std::clamp(gridX_, 1u, 512u);
        const std::uint32_t gy = std::clamp(gridY_, 1u, 512u);
        const std::uint32_t gz = std::clamp(gridZ_, 1u, 512u);
        const std::uint64_t total64 = static_cast<std::uint64_t>(gx) * gy * gz;
        const std::uint32_t total = static_cast<std::uint32_t>((std::min)(total64, static_cast<std::uint64_t>(kMaxInstances)));
        candidates.reserve(total);

        const Vector3f origin = centered_
            ? Vector3f(
                -0.5f * static_cast<float>(gx - 1u) * gridSpacing_.x,
                -0.5f * static_cast<float>(gy - 1u) * gridSpacing_.y,
                -0.5f * static_cast<float>(gz - 1u) * gridSpacing_.z)
            : Vector3f::ZERO;
        const Vector3f halfSpan(
            (std::max)(0.5f * static_cast<float>(gx - 1u) * std::fabs(gridSpacing_.x), 1e-4f),
            (std::max)(0.5f * static_cast<float>(gy - 1u) * std::fabs(gridSpacing_.y), 1e-4f),
            (std::max)(0.5f * static_cast<float>(gz - 1u) * std::fabs(gridSpacing_.z), 1e-4f));
        const float maxR = std::sqrt(halfSpan.x * halfSpan.x + halfSpan.y * halfSpan.y);

        std::uint32_t emitted = 0u;
        for (std::uint32_t z = 0u; z < gz && emitted < total; ++z)
        {
            for (std::uint32_t y = 0u; y < gy && emitted < total; ++y)
            {
                for (std::uint32_t x = 0u; x < gx && emitted < total; ++x)
                {
                    ++emitted;
                    if (!keepRng.Chance(keepProbability_))
                    {
                        ++rejectedCount_;
                        continue;
                    }
                    CandidatePlacement c;
                    c.position = Vector3f(
                        origin.x + static_cast<float>(x) * gridSpacing_.x,
                        origin.y + static_cast<float>(y) * gridSpacing_.y,
                        origin.z + static_cast<float>(z) * gridSpacing_.z);
                    if (centered_ && maxR > 1e-4f)
                        c.radialFactor = std::clamp(std::sqrt(c.position.x * c.position.x + c.position.y * c.position.y) / maxR, 0.0f, 1.0f);
                    candidates.push_back(c);
                }
            }
        }
    }
    else if (mode_ == InstanceDistributionMode::Radial)
    {
        const std::uint32_t targetCount = (std::min)(count_, kMaxInstances);
        const std::uint32_t rings = std::clamp(radialRings_, 1u, 256u);
        const float rMin = (std::min)(innerRadius_, outerRadius_);
        const float rMax = (std::max)(innerRadius_, outerRadius_);
        const float zMin = (std::min)(heightRange_.x, heightRange_.y);
        const float zMax = (std::max)(heightRange_.x, heightRange_.y);
        candidates.reserve(targetCount);

        const bool closedFullCircle = std::fabs(sweepDeg_) >= 359.999f && std::fabs(spiralTurns_) < 1e-5f;
        for (std::uint32_t i = 0u; i < targetCount; ++i)
        {
            if (!keepRng.Chance(keepProbability_))
            {
                ++rejectedCount_;
                continue;
            }
            const float u = targetCount > 1u ? static_cast<float>(i) / static_cast<float>(targetCount - 1u) : 0.0f;
            float radius = rMax;
            float angleDeg = startAngleDeg_;
            if (std::fabs(spiralTurns_) > 1e-5f)
            {
                radius = rMin + (rMax - rMin) * u;
                angleDeg = startAngleDeg_ + u * (sweepDeg_ + spiralTurns_ * 360.0f);
            }
            else if (rings > 1u)
            {
                const std::uint32_t perRing = (std::max)(1u, (targetCount + rings - 1u) / rings);
                const std::uint32_t ringIdx = (std::min)(i / perRing, rings - 1u);
                const std::uint32_t inRing = i % perRing;
                const float ringT = rings > 1u ? static_cast<float>(ringIdx) / static_cast<float>(rings - 1u) : 1.0f;
                radius = rMin + (rMax - rMin) * ringT;
                const float denom = closedFullCircle ? static_cast<float>(perRing)
                    : static_cast<float>((std::max)(1u, perRing - 1u));
                angleDeg = startAngleDeg_ + (static_cast<float>(inRing) / denom) * sweepDeg_;
            }
            else
            {
                radius = rMax > 0.0f ? rMax : rMin;
                const float denom = closedFullCircle ? static_cast<float>((std::max)(1u, targetCount))
                    : static_cast<float>((std::max)(1u, targetCount - 1u));
                angleDeg = startAngleDeg_ + (static_cast<float>(i) / denom) * sweepDeg_;
            }

            const float rad = angleDeg * kDegToRad;
            CandidatePlacement c;
            c.position = Vector3f(
                radius * std::cos(rad),
                radius * std::sin(rad),
                zMin == zMax ? zMin : posRng.RangeFloat(zMin, zMax));
            if (alignToDirection_)
            {
                c.hasBaseYaw = true;
                c.baseYawDeg = angleDeg;
            }
            c.radialFactor = rMax > 1e-4f ? std::clamp(radius / rMax, 0.0f, 1.0f) : 0.0f;
            candidates.push_back(c);
        }
    }
    else if (mode_ == InstanceDistributionMode::ScatterBox || mode_ == InstanceDistributionMode::ScatterDisk)
    {
        const std::uint32_t targetCount = (std::min)(count_, kMaxInstances);
        candidates.reserve(targetCount);

        const bool isBox = (mode_ == InstanceDistributionMode::ScatterBox);
        const Vector3f halfExtents(
            (std::max)(0.0f, boxExtents_.x * 0.5f),
            (std::max)(0.0f, boxExtents_.y * 0.5f),
            (std::max)(0.0f, boxExtents_.z * 0.5f));
        const float rMin = (std::max)(0.0f, (std::min)(innerRadius_, outerRadius_));
        const float rMax = (std::max)(0.0f, (std::max)(innerRadius_, outerRadius_));
        const float zMin = (std::min)(heightRange_.x, heightRange_.y);
        const float zMax = (std::max)(heightRange_.x, heightRange_.y);
        const bool flatZ = isBox ? (halfExtents.z <= 1e-6f) : (std::fabs(zMax - zMin) <= 1e-6f);
        const Vector3f box(halfExtents.x, halfExtents.y, flatZ ? 0.0f : halfExtents.z);

        // Optional natural cluster centers
        std::vector<Vector3f> clusters;
        const std::uint32_t numClusters = (std::min)(clusterCount_, 256u);
        if (numClusters > 0u)
        {
            clusters.reserve(numClusters);
            for (std::uint32_t c = 0u; c < numClusters; ++c)
            {
                if (isBox)
                {
                    clusters.push_back(SampleRange(clusterRng, -box, box));
                }
                else
                {
                    const float u = clusterRng.NextFloat01();
                    const float r = std::sqrt(rMin * rMin + (rMax * rMax - rMin * rMin) * u);
                    const float angle = (startAngleDeg_ + clusterRng.NextFloat01() * sweepDeg_) * kDegToRad;
                    const float z = flatZ ? zMin : clusterRng.RangeFloat(zMin, zMax);
                    clusters.push_back(Vector3f(r * std::cos(angle), r * std::sin(angle), z));
                }
            }
        }

        const float maxBoxR = std::sqrt(halfExtents.x * halfExtents.x + halfExtents.y * halfExtents.y);
        auto samplePoint = [&]() -> Vector3f {
            if (!clusters.empty())
            {
                const Vector3f& center = clusters[posRng.NextBounded(static_cast<std::uint32_t>(clusters.size()))];
                const float sigma = (std::max)(clusterRadius_, 0.01f) * 0.5f;
                const auto offset = [&] { return posRng.NextNormal(0.0f, sigma); };
                Vector3f p = center + SampleAxes(offset, offset, [&] { return flatZ ? 0.0f : offset(); });
                if (isBox)
                {
                    p.x = std::clamp(p.x, -halfExtents.x, halfExtents.x);
                    p.y = std::clamp(p.y, -halfExtents.y, halfExtents.y);
                    if (!flatZ)
                        p.z = std::clamp(p.z, -halfExtents.z, halfExtents.z);
                }
                else
                {
                    const float rr = std::sqrt(p.x * p.x + p.y * p.y);
                    if (rr > rMax && rr > 1e-6f)
                    {
                        const float s = rMax / rr;
                        p.x *= s;
                        p.y *= s;
                    }
                    else if (rr < rMin)
                    {
                        if (rr > 1e-6f)
                        {
                            const float s = rMin / rr;
                            p.x *= s;
                            p.y *= s;
                        }
                        else
                        {
                            const float a = posRng.NextFloat01() * kTwoPi;
                            p.x = rMin * std::cos(a);
                            p.y = rMin * std::sin(a);
                        }
                    }
                    p.z = flatZ ? zMin : std::clamp(p.z, zMin, zMax);
                }
                return p;
            }

            if (isBox)
            {
                return SampleRange(posRng, -box, box);
            }
            const float u = posRng.NextFloat01();
            const float r = std::sqrt(rMin * rMin + (rMax * rMax - rMin * rMin) * u);
            const float angle = (startAngleDeg_ + posRng.NextFloat01() * sweepDeg_) * kDegToRad;
            const float z = flatZ ? zMin : posRng.RangeFloat(zMin, zMax);
            return Vector3f(r * std::cos(angle), r * std::sin(angle), z);
        };

        const bool useMinDist = minDistance_ > 1e-5f;
        SpatialHashGrid grid;
        if (useMinDist)
            grid.Init(minDistance_, flatZ, targetCount);
        const std::uint32_t maxAttempts = useMinDist ? std::clamp(maxPlacementAttempts_, 1u, 128u) : 1u;

        for (std::uint32_t i = 0u; i < targetCount; ++i)
        {
            if (!keepRng.Chance(keepProbability_))
            {
                ++rejectedCount_;
                continue;
            }
            bool placed = false;
            Vector3f chosen = Vector3f::ZERO;
            for (std::uint32_t attempt = 0u; attempt < maxAttempts; ++attempt)
            {
                const Vector3f p = samplePoint();
                if (!useMinDist || grid.Fits(p))
                {
                    chosen = p;
                    placed = true;
                    break;
                }
            }
            if (!placed)
            {
                ++rejectedCount_;
                continue;
            }
            if (useMinDist)
                grid.Insert(chosen);

            CandidatePlacement c;
            c.position = chosen;
            const float rr = std::sqrt(chosen.x * chosen.x + chosen.y * chosen.y);
            if (!isBox && alignToDirection_ && rr > 1e-5f)
            {
                c.hasBaseYaw = true;
                c.baseYawDeg = std::atan2(chosen.y, chosen.x) * kRadToDeg;
            }
            const float denom = isBox ? maxBoxR : rMax;
            c.radialFactor = denom > 1e-4f ? std::clamp(rr / denom, 0.0f, 1.0f) : 0.0f;
            candidates.push_back(c);
        }
    }
    else if (mode_ == InstanceDistributionMode::Path)
    {
        const std::uint32_t targetCount = (std::min)(count_, kMaxInstances);
        if (pathPoints_.size() >= 2 && targetCount > 0u)
        {
            std::vector<float> cumLen(pathPoints_.size(), 0.0f);
            for (std::size_t i = 1; i < pathPoints_.size(); ++i)
            {
                const float seg = (pathPoints_[i] - pathPoints_[i - 1]).Length();
                cumLen[i] = cumLen[i - 1] + seg;
            }
            const float totalLen = cumLen.back();
            if (totalLen > 1e-6f)
            {
                candidates.reserve(targetCount);
                std::size_t segIdx = 0;
                for (std::uint32_t i = 0u; i < targetCount; ++i)
                {
                    if (!keepRng.Chance(keepProbability_))
                    {
                        ++rejectedCount_;
                        continue;
                    }
                    const float u = targetCount > 1u
                        ? static_cast<float>(i) / static_cast<float>(targetCount - 1u)
                        : 0.0f;
                    const float targetDist = u * totalLen;
                    while (segIdx + 1 < pathPoints_.size() - 1 && cumLen[segIdx + 1] < targetDist)
                        ++segIdx;
                    const float segStart = cumLen[segIdx];
                    const float segEnd = cumLen[segIdx + 1];
                    const float segLen = (std::max)(segEnd - segStart, 1e-6f);
                    const float t = std::clamp((targetDist - segStart) / segLen, 0.0f, 1.0f);
                    const Vector3f& a = pathPoints_[segIdx];
                    const Vector3f& b = pathPoints_[segIdx + 1];
                    Vector3f pos = a + (b - a) * t;
                    Vector3f tangent = b - a;
                    const float tLen = tangent.Length();
                    if (tLen > 1e-6f)
                        tangent = tangent * (1.0f / tLen);
                    else
                        tangent = Vector3f::UNIT_Y;

                    if (lateralSpread_ > 0.0f)
                    {
                        Vector3f side(-tangent.y, tangent.x, 0.0f);
                        const float sideLen = side.Length();
                        if (sideLen > 1e-5f)
                            side = side * (1.0f / sideLen);
                        else
                            side = Vector3f::UNIT_X;
                        pos = pos + side * posRng.RangeFloat(-lateralSpread_, lateralSpread_);
                    }

                    CandidatePlacement c;
                    c.position = pos;
                    if (alignToDirection_)
                    {
                        c.hasBaseYaw = true;
                        c.baseYawDeg = std::atan2(tangent.y, tangent.x) * kRadToDeg;
                    }
                    c.radialFactor = std::fabs(u * 2.0f - 1.0f);
                    candidates.push_back(c);
                }
            }
        }
    }

    generatedInstances_.reserve(candidates.size());
    gpuData_.reserve(candidates.size());

    for (const CandidatePlacement& c : candidates)
    {
        InstanceRecord rec;
        rec.position = c.position;

        // Position jitter (independent substream)
        if (positionJitter_.x > 0.0f)
            rec.position.x += jitterRng.RangeFloat(-positionJitter_.x, positionJitter_.x);
        if (positionJitter_.y > 0.0f)
            rec.position.y += jitterRng.RangeFloat(-positionJitter_.y, positionJitter_.y);
        if (positionJitter_.z > 0.0f)
            rec.position.z += jitterRng.RangeFloat(-positionJitter_.z, positionJitter_.z);

        // Rotation variation (independent substream)
        Vector3f eulerDeg = SampleRange(rotRng, rotationMinDeg_, rotationMaxDeg_);
        if (c.hasBaseYaw)
            eulerDeg.z += c.baseYawDeg;
        Transform rotTr;
        rotTr.SetEulerDegrees(eulerDeg);
        rec.rotation = rotTr.GetRotation();

        // Scale variation + radial falloff (independent substream)
        Vector3f sc;
        if (uniformScale_)
        {
            const float s = scaleRng.RangeFloat(scaleMin_.x, scaleMax_.x);
            sc = Vector3f(s, s, s);
        }
        else
        {
            sc = SampleRange(scaleRng, scaleMin_, scaleMax_);
        }
        if (scaleFalloff_ > 0.0f)
        {
            const float factor = (std::max)(0.05f, 1.0f - std::clamp(scaleFalloff_, 0.0f, 1.0f) * c.radialFactor);
            sc = sc * factor;
        }
        sc.x = (std::max)(0.001f, sc.x);
        sc.y = (std::max)(0.001f, sc.y);
        sc.z = (std::max)(0.001f, sc.z);
        rec.scale = sc;

        // Optional pivot alignment along local Z using rotated+scaled prototype AABB
        if (pivotAlign_ != InstancePivotAlign::None && hasProtoBounds)
        {
            Transform rsTr;
            rsTr.SetRotation(rec.rotation);
            rsTr.SetScale(rec.scale);
            const AABB oriented = TransformAabbByMatrix(prototypeLocalBounds, rsTr.GetMatrix());
            if (IsValidAabb(oriented))
            {
                if (pivotAlign_ == InstancePivotAlign::Bottom)
                    rec.position.z -= oriented.vMin.z;
                else if (pivotAlign_ == InstancePivotAlign::Top)
                    rec.position.z -= oriented.vMax.z;
            }
        }

        // Per-instance color variation (independent substream)
        if (colorMode_ == InstanceColorMode::TintRange)
        {
            const float t = colorRng.NextFloat01();
            rec.colorTint = Vector4f(
                colorTintA_.x + (colorTintB_.x - colorTintA_.x) * t,
                colorTintA_.y + (colorTintB_.y - colorTintA_.y) * t,
                colorTintA_.z + (colorTintB_.z - colorTintA_.z) * t,
                colorTintA_.w + (colorTintB_.w - colorTintA_.w) * t);
        }
        else if (colorMode_ == InstanceColorMode::HsvJitter)
        {
            float h = 0.0f, s = 0.0f, v = 0.0f;
            RgbToHsv(colorTintA_.x, colorTintA_.y, colorTintA_.z, h, s, v);
            h += colorRng.RangeFloat(-hsvJitter_.x, hsvJitter_.x);
            s += colorRng.RangeFloat(-hsvJitter_.y, hsvJitter_.y);
            v += colorRng.RangeFloat(-hsvJitter_.z, hsvJitter_.z);
            float r = 1.0f, g = 1.0f, b = 1.0f;
            HsvToRgb(h, s, v, r, g, b);
            rec.colorTint = Vector4f(r, g, b, std::clamp(colorTintA_.w, 0.0f, 1.0f));
        }
        else
        {
            rec.colorTint = Vector4f(1.0f, 1.0f, 1.0f, 1.0f);
        }

        const Matrix4f m = BuildInstanceLocalMatrix(rec);
        generatedInstances_.push_back(rec);
        gpuData_.push_back(PackGpuInstanceData(rec));
        if (hasProtoBounds)
            localBounds_.Merge(TransformAabbByMatrix(prototypeLocalBounds, m));
        else
            localBounds_.Merge(rec.position);
    }
}

const std::vector<InstanceRecord>& InstanceComponent::Instances() const
{
    EnsureGenerated();
    return generatedInstances_;
}

const std::vector<GpuInstanceData>& InstanceComponent::GpuData() const
{
    EnsureGenerated();
    return gpuData_;
}

std::uint32_t InstanceComponent::InstanceCount() const
{
    EnsureGenerated();
    return static_cast<std::uint32_t>(generatedInstances_.size());
}

std::uint32_t InstanceComponent::RejectedCount() const
{
    EnsureGenerated();
    return rejectedCount_;
}

std::uint64_t InstanceComponent::GenerationRevision() const
{
    EnsureGenerated();
    return generationRevision_;
}

std::uint64_t InstanceComponent::GenerationToken() const
{
    EnsureGenerated();
    return generationToken_;
}

AABB InstanceComponent::LocalBounds() const
{
    EnsureGenerated();
    return localBounds_;
}

void InstanceComponent::SetExplicitInstances(std::vector<InstanceRecord> records, nlohmann::json surfaceRule)
{
    surfaceRule_ = std::move(surfaceRule);
    if (records.size() > kMaxInstances)
        records.resize(kMaxInstances);
    explicitInstances_ = std::move(records);
    mode_ = InstanceDistributionMode::Explicit;
    MarkDirty();
    MarkSceneDirty("instance.set_instances");
}

void InstanceComponent::AppendExplicitInstances(const std::vector<InstanceRecord>& records)
{
    surfaceRule_ = nullptr;
    const std::size_t remaining = explicitInstances_.size() < kMaxInstances
        ? (kMaxInstances - explicitInstances_.size())
        : 0u;
    const std::size_t toAdd = (std::min)(remaining, records.size());
    explicitInstances_.insert(explicitInstances_.end(), records.begin(), records.begin() + toAdd);
    mode_ = InstanceDistributionMode::Explicit;
    MarkDirty();
    MarkSceneDirty("instance.append_instances");
}

void InstanceComponent::ClearExplicitInstances()
{
    surfaceRule_ = nullptr;
    explicitInstances_.clear();
    MarkDirty();
    MarkSceneDirty("instance.clear_instances");
}

void InstanceComponent::BakeToExplicit(const AABB& prototypeLocalBounds)
{
    surfaceRule_ = nullptr;
    EnsureGenerated(prototypeLocalBounds);
    explicitInstances_ = generatedInstances_;
    mode_ = InstanceDistributionMode::Explicit;
    MarkDirty();
    EnsureGenerated(prototypeLocalBounds);
    MarkSceneDirty("instance.bake");
}

const TypeDesc& InstanceComponent::StaticTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<InstanceComponent>(
        "Instance", "GPU hardware instancing with deterministic procedural distribution")
        .Field("enabled", &InstanceComponent::enabled_).Summary().Default(true)
        .EnumField("mode", &InstanceComponent::mode_, &GetInstanceDistributionModeEnum())
            .Summary().Default(InstanceDistributionMode::Grid)
            .OnChanged([](InstanceComponent& c) { c.surfaceRule_ = nullptr; c.MarkDirty(); })
        .Field("seed", &InstanceComponent::seed_).Summary().Default(std::uint64_t{1337})
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("stream_id", &InstanceComponent::streamId_).Default(std::uint64_t{0})
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("count", &InstanceComponent::count_).Summary().Range(0.0, static_cast<double>(kMaxInstances)).Default(16u)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("grid_x", &InstanceComponent::gridX_).Range(1.0, 2048.0).Default(4u)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("grid_y", &InstanceComponent::gridY_).Range(1.0, 2048.0).Default(4u)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("grid_z", &InstanceComponent::gridZ_).Range(1.0, 512.0).Default(1u)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("grid_spacing", &InstanceComponent::gridSpacing_).Unit("meters").Default(Vector3f(2.0f, 2.0f, 2.0f))
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("centered", &InstanceComponent::centered_).Default(true)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("box_extents", &InstanceComponent::boxExtents_).Min(0.0).Unit("meters").Default(Vector3f(10.0f, 10.0f, 0.0f))
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("inner_radius", &InstanceComponent::innerRadius_).Min(0.0).Unit("meters").Default(0.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("outer_radius", &InstanceComponent::outerRadius_).Min(0.0).Unit("meters").Default(8.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("start_angle_deg", &InstanceComponent::startAngleDeg_).Unit("deg").Default(0.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("sweep_deg", &InstanceComponent::sweepDeg_).Range(-3600.0, 3600.0).Unit("deg").Default(360.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("radial_rings", &InstanceComponent::radialRings_).Range(1.0, 256.0).Default(1u)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("spiral_turns", &InstanceComponent::spiralTurns_).Range(-100.0, 100.0).Default(0.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("height_range", &InstanceComponent::heightRange_).Unit("meters").Default(Vector2f(0.0f, 0.0f))
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("path_points", &InstanceComponent::pathPoints_)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("lateral_spread", &InstanceComponent::lateralSpread_).Min(0.0).Unit("meters").Default(0.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("align_to_direction", &InstanceComponent::alignToDirection_).Default(false)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("min_distance", &InstanceComponent::minDistance_).Min(0.0).Unit("meters").Default(0.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("max_placement_attempts", &InstanceComponent::maxPlacementAttempts_).Range(1.0, 128.0).Default(16u)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("cluster_count", &InstanceComponent::clusterCount_).Range(0.0, 256.0).Default(0u)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("cluster_radius", &InstanceComponent::clusterRadius_).Min(0.01).Unit("meters").Default(2.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("keep_probability", &InstanceComponent::keepProbability_).Range(0.0, 1.0).Default(1.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("position_jitter", &InstanceComponent::positionJitter_).Min(0.0).Unit("meters").Default(Vector3f::ZERO)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("rotation_min_deg", &InstanceComponent::rotationMinDeg_).Unit("deg").Default(Vector3f::ZERO)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("rotation_max_deg", &InstanceComponent::rotationMaxDeg_).Unit("deg").Default(Vector3f::ZERO)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("uniform_scale", &InstanceComponent::uniformScale_).Default(true)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("scale_min", &InstanceComponent::scaleMin_).Min(0.001).Default(Vector3f::ONE)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("scale_max", &InstanceComponent::scaleMax_).Min(0.001).Default(Vector3f::ONE)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("scale_falloff", &InstanceComponent::scaleFalloff_).Range(0.0, 1.0).Default(0.0f)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .EnumField("pivot_align", &InstanceComponent::pivotAlign_, &GetInstancePivotAlignEnum())
            .Default(InstancePivotAlign::None)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .EnumField("color_mode", &InstanceComponent::colorMode_, &GetInstanceColorModeEnum())
            .Default(InstanceColorMode::None)
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("color_tint_a", &InstanceComponent::colorTintA_).AsColor().Range(0.0, 1.0).Default(Vector4f(1.0f, 1.0f, 1.0f, 1.0f))
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("color_tint_b", &InstanceComponent::colorTintB_).AsColor().Range(0.0, 1.0).Default(Vector4f(1.0f, 1.0f, 1.0f, 1.0f))
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .Field("hsv_jitter", &InstanceComponent::hsvJitter_).Range(0.0, 1.0).Default(Vector3f(0.05f, 0.1f, 0.1f))
            .OnChanged([](InstanceComponent& c) { c.MarkDirty(); })
        .JsonProperty("explicit_instances",
            [](const InstanceComponent& c, AgentDetailLevel detail) -> nlohmann::json {
                nlohmann::json arr = nlohmann::json::array();
                if (detail == AgentDetailLevel::Full && c.mode_ == InstanceDistributionMode::Explicit)
                {
                    for (const auto& rec : c.explicitInstances_)
                        arr.push_back(SerializeInstanceRecord(rec));
                }
                return arr;
            },
            [](InstanceComponent& c, const nlohmann::json& val, std::string& err) -> bool {
                std::vector<InstanceRecord> parsed;
                if (!ParseInstanceRecordList(val, parsed, err))
                    return false;
                c.surfaceRule_ = nullptr;
                c.explicitInstances_ = std::move(parsed);
                c.MarkDirty();
                return true;
            },
            [](const nlohmann::json& val, std::string& err) -> bool {
                std::vector<InstanceRecord> parsed;
                return ParseInstanceRecordList(val, parsed, err);
            })
        .Property<std::uint32_t>("instance_count", [](const InstanceComponent& c) { return c.InstanceCount(); })
            .ReadOnly().Summary()
        .Property<std::uint32_t>("rejected_count", [](const InstanceComponent& c) { return c.RejectedCount(); })
            .ReadOnly()
        .Property<std::uint64_t>("generation_revision", [](const InstanceComponent& c) { return c.GenerationRevision(); })
            .ReadOnly()
        .Property<AABB>("local_bounds", [](const InstanceComponent& c) { return c.LocalBounds(); })
            .ReadOnly()
        .Action("regenerate", "Force rebuild of instances with optional seed or stream_id.",
            R"({"properties":{"seed":{"type":"integer"},"stream_id":{"type":"integer"}},"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](InstanceComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                if (const auto it = args.find("seed"); it != args.end())
                {
                    std::uint64_t v = 0;
                    if (!ReflectionDetail::ParseUInt64(*it, v, std::nullopt, std::nullopt, err))
                    {
                        ok = false;
                        return nlohmann::json::object();
                    }
                    c.seed_ = v;
                }
                if (const auto it = args.find("stream_id"); it != args.end())
                {
                    std::uint64_t v = 0;
                    if (!ReflectionDetail::ParseUInt64(*it, v, std::nullopt, std::nullopt, err))
                    {
                        ok = false;
                        return nlohmann::json::object();
                    }
                    c.streamId_ = v;
                }
                c.Regenerate();
                c.MarkSceneDirty("instance.regenerate");
                ok = true;
                return c.Serialize(AgentDetailLevel::Summary);
            })
        .Action("randomize_seed", "Deterministically advance seed and regenerate instances.",
            R"({"properties":{"salt":{"type":"integer"}},"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](InstanceComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                std::uint64_t salt = c.GenerationRevision() + 1ull;
                if (const auto it = args.find("salt"); it != args.end())
                {
                    if (!ReflectionDetail::ParseUInt64(*it, salt, std::nullopt, std::nullopt, err))
                    {
                        ok = false;
                        return nlohmann::json::object();
                    }
                }
                c.seed_ = HashSeed64(c.seed_, salt);
                c.Regenerate();
                c.MarkSceneDirty("instance.randomize_seed");
                ok = true;
                return c.Serialize(AgentDetailLevel::Summary);
            })
        .Action("bake_to_explicit", "Bake procedurally generated instances into explicit_instances and switch mode to explicit.",
            R"({"properties":{},"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](InstanceComponent& c, const nlohmann::json&, bool& ok, std::string&) -> nlohmann::json {
                c.BakeToExplicit();
                ok = true;
                return c.Serialize(AgentDetailLevel::Summary);
            })
        .Action("set_instances", "Replace explicit_instances and switch mode to explicit.",
            R"({"properties":{"instances":{"type":"array"}},"required":["instances"],"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](InstanceComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                if (!args.contains("instances"))
                {
                    ok = false;
                    err = "Missing 'instances' array.";
                    return nlohmann::json::object();
                }
                std::vector<InstanceRecord> parsed;
                if (!ParseInstanceRecordList(args["instances"], parsed, err))
                {
                    ok = false;
                    return nlohmann::json::object();
                }
                c.SetExplicitInstances(std::move(parsed));
                c.Regenerate();
                ok = true;
                return c.Serialize(AgentDetailLevel::Summary);
            })
        .Action("append_instances", "Append records to explicit_instances and switch mode to explicit.",
            R"({"properties":{"instances":{"type":"array"}},"required":["instances"],"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](InstanceComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                if (!args.contains("instances"))
                {
                    ok = false;
                    err = "Missing 'instances' array.";
                    return nlohmann::json::object();
                }
                std::vector<InstanceRecord> parsed;
                if (!ParseInstanceRecordList(args["instances"], parsed, err))
                {
                    ok = false;
                    return nlohmann::json::object();
                }
                if (c.explicitInstances_.size() + parsed.size() > kMaxInstances)
                {
                    ok = false;
                    err = "Appending instances would exceed maximum of " + std::to_string(kMaxInstances) + ".";
                    return nlohmann::json::object();
                }
                c.AppendExplicitInstances(parsed);
                c.Regenerate();
                ok = true;
                return c.Serialize(AgentDetailLevel::Summary);
            })
        .Action("clear_instances", "Clear explicit_instances.",
            R"({"properties":{},"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](InstanceComponent& c, const nlohmann::json&, bool& ok, std::string&) -> nlohmann::json {
                c.ClearExplicitInstances();
                c.Regenerate();
                ok = true;
                return c.Serialize(AgentDetailLevel::Summary);
            })
        .Action("query_instances", "Query generated instances with pagination (offset, limit).",
            R"({"properties":{"limit":{"type":"integer"},"offset":{"type":"integer"}},"type":"object"})"_schema,
            AgentPermission::ReadOnly,
            [](InstanceComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                std::uint64_t offset = 0;
                std::uint64_t limit = 32;
                if (const auto it = args.find("offset"); it != args.end())
                {
                    if (!ReflectionDetail::ParseUInt64(*it, offset, 0.0, static_cast<double>(kMaxInstances), err))
                    {
                        ok = false;
                        return nlohmann::json::object();
                    }
                }
                if (const auto it = args.find("limit"); it != args.end())
                {
                    if (!ReflectionDetail::ParseUInt64(*it, limit, 1.0, 256.0, err))
                    {
                        ok = false;
                        return nlohmann::json::object();
                    }
                }
                const auto& list = c.Instances();
                const std::size_t total = list.size();
                const std::size_t start = (std::min)(static_cast<std::size_t>(offset), total);
                const std::size_t end = (std::min)(start + static_cast<std::size_t>(limit), total);
                nlohmann::json rows = nlohmann::json::array();
                for (std::size_t i = start; i < end; ++i)
                {
                    nlohmann::json row = SerializeInstanceRecord(list[i]);
                    row["index"] = i;
                    rows.push_back(std::move(row));
                }
                nlohmann::json result{
                    {"total", total},
                    {"offset", start},
                    {"count", rows.size()},
                    {"instances", std::move(rows)},
                };
                if (end < total)
                    result["next_offset"] = end;
                ok = true;
                return result;
            })
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> InstanceComponent::Clone() const
{
    auto copy = std::make_unique<InstanceComponent>(*this);
    copy->MarkDirty();
    return copy;
}

} // namespace Aurora
