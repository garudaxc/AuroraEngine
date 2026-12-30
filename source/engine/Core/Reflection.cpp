#include "Core/Reflection.h"
#include "Render/Environment/AtmosphereFog.h"
#include "Render/PostProcess/BloomPass.h"
#include "Render/Environment/InfiniteGround.h"
#include "Render/Diagnostics/RenderVisualization.h"
#include "Render/Lighting/RtaoPass.h"
#include "Render/Lighting/RtShadowPass.h"
#include "Render/Environment/StudioEnvironment.h"

#include <cmath>
#include <limits>

namespace Aurora
{

const char* FieldTypeName(FieldType type)
{
    switch (type)
    {
    case FieldType::Bool: return "bool";
    case FieldType::Int32: return "int32";
    case FieldType::UInt32: return "uint32";
    case FieldType::Int64: return "int64";
    case FieldType::UInt64: return "uint64";
    case FieldType::Float: return "float";
    case FieldType::Double: return "double";
    case FieldType::String: return "string";
    case FieldType::Path: return "path";
    case FieldType::Enum: return "enum";
    case FieldType::Vec2: return "vec2";
    case FieldType::Vec3: return "vec3";
    case FieldType::Vec4: return "vec4";
    case FieldType::Quat: return "quat";
    case FieldType::Color3: return "color3";
    case FieldType::Color4: return "color4";
    case FieldType::AABB: return "aabb";
    case FieldType::Struct: return "struct";
    case FieldType::StringList: return "string_list";
    case FieldType::Vec3List: return "vec3_list";
    case FieldType::Json: return "json";
    }
    return "unknown";
}

const char* EnumDesc::NameOf(std::int64_t value) const
{
    for (const auto& entry : entries)
    {
        if (entry.value == value)
            return entry.name.c_str();
    }
    return nullptr;
}

bool EnumDesc::ValueOf(std::string_view token, std::int64_t& outValue) const
{
    for (const auto& entry : entries)
    {
        if (entry.name == token)
        {
            outValue = entry.value;
            return true;
        }
    }
    return false;
}

const FieldDesc* TypeDesc::FindField(std::string_view fieldName) const
{
    for (const auto& f : fields)
    {
        if (f.name == fieldName)
            return &f;
    }
    return nullptr;
}

const ActionDesc* TypeDesc::FindAction(std::string_view actionName) const
{
    for (const auto& a : actions)
    {
        if (a.name == actionName)
            return &a;
    }
    return nullptr;
}

namespace ReflectionDetail
{

bool ParseBool(const nlohmann::json& v, bool& out, std::string& error)
{
    if (!v.is_boolean())
    {
        error = "Expected boolean value.";
        return false;
    }
    out = v.get<bool>();
    return true;
}

bool ParseInt64(const nlohmann::json& v, std::int64_t& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error)
{
    if (!v.is_number_integer())
    {
        error = "Expected integer value.";
        return false;
    }
    if (v.is_number_unsigned() &&
        v.get<std::uint64_t>() > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
    {
        error = "Integer value exceeds int64 maximum.";
        return false;
    }
    const std::int64_t parsed = v.get<std::int64_t>();
    if (minV && static_cast<double>(parsed) < *minV)
    {
        error = "Value is below minimum " + std::to_string(*minV) + ".";
        return false;
    }
    if (maxV && static_cast<double>(parsed) > *maxV)
    {
        error = "Value exceeds maximum " + std::to_string(*maxV) + ".";
        return false;
    }
    out = parsed;
    return true;
}

bool ParseUInt64(const nlohmann::json& v, std::uint64_t& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error)
{
    std::uint64_t parsed = 0;
    if (v.is_number_unsigned())
    {
        parsed = v.get<std::uint64_t>();
    }
    else if (v.is_number_integer())
    {
        const std::int64_t signedVal = v.get<std::int64_t>();
        if (signedVal < 0)
        {
            error = "Expected non-negative integer value.";
            return false;
        }
        parsed = static_cast<std::uint64_t>(signedVal);
    }
    else
    {
        error = "Expected unsigned integer value.";
        return false;
    }
    if (minV && static_cast<double>(parsed) < *minV)
    {
        error = "Value is below minimum " + std::to_string(*minV) + ".";
        return false;
    }
    if (maxV && static_cast<double>(parsed) > *maxV)
    {
        error = "Value exceeds maximum " + std::to_string(*maxV) + ".";
        return false;
    }
    out = parsed;
    return true;
}

bool ParseDouble(const nlohmann::json& v, double& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error)
{
    if (!v.is_number())
    {
        error = "Expected numeric value.";
        return false;
    }
    const double parsed = v.get<double>();
    if (!std::isfinite(parsed))
    {
        error = "Expected finite numeric value.";
        return false;
    }
    if (minV && parsed < *minV)
    {
        error = "Value is below minimum " + std::to_string(*minV) + ".";
        return false;
    }
    if (maxV && parsed > *maxV)
    {
        error = "Value exceeds maximum " + std::to_string(*maxV) + ".";
        return false;
    }
    out = parsed;
    return true;
}

bool FieldTraits<float>::FromJson(const nlohmann::json& j, float& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& err)
{
    // JSON can contain either the declared decimal limit or its stored float
    // representation (e.g. a saved 0.01f). Accept both without a fixed epsilon.
    if (minV && float(*minV) < *minV) minV = float(*minV);
    if (maxV && float(*maxV) > *maxV) maxV = float(*maxV);
    double value = 0.0;
    if (!ParseDouble(j, value, minV, maxV, err))
        return false;
    const float parsed = static_cast<float>(value);
    if (!std::isfinite(parsed))
    {
        err = "Expected finite 32-bit float value.";
        return false;
    }
    out = parsed;
    return true;
}

bool ParseString(const nlohmann::json& v, std::string& out, std::string& error)
{
    if (!v.is_string())
    {
        error = "Expected string value.";
        return false;
    }
    out = v.get<std::string>();
    return true;
}

bool ParseStringList(const nlohmann::json& v, std::vector<std::string>& out, std::string& error)
{
    if (!v.is_array())
    {
        error = "Expected array of strings.";
        return false;
    }
    std::vector<std::string> parsed;
    parsed.reserve(v.size());
    for (const auto& item : v)
    {
        if (!item.is_string())
        {
            error = "Expected all elements to be strings.";
            return false;
        }
        parsed.push_back(item.get<std::string>());
    }
    out = std::move(parsed);
    return true;
}

bool ParseVec3List(const nlohmann::json& v, std::vector<Vector3f>& out, std::string& error)
{
    if (!v.is_array())
    {
        error = "Expected array of 3D vectors.";
        return false;
    }
    if (v.size() > 4096)
    {
        error = "Vector list exceeds maximum length of 4096.";
        return false;
    }
    std::vector<Vector3f> parsed;
    parsed.reserve(v.size());
    for (std::size_t i = 0; i < v.size(); ++i)
    {
        Vector3f pt;
        if (!ParseVec3(v[i], pt, std::nullopt, std::nullopt, error))
        {
            error = "Element " + std::to_string(i) + ": " + error;
            return false;
        }
        parsed.push_back(pt);
    }
    out = std::move(parsed);
    return true;
}

namespace
{

bool ParseFloatArray(const nlohmann::json& v, float* out, std::size_t count,
    std::optional<double> minV, std::optional<double> maxV, std::string& error)
{
    if (!v.is_array() || v.size() != count)
    {
        error = "Expected numeric array of length " + std::to_string(count) + ".";
        return false;
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        if (!FieldTraits<float>::FromJson(v[i], out[i], minV, maxV, error))
            return false;
    }
    return true;
}

} // namespace

bool ParseVec2(const nlohmann::json& v, Vector2f& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error)
{
    float buf[2]{};
    if (!ParseFloatArray(v, buf, 2, minV, maxV, error))
        return false;
    out.Set(buf[0], buf[1]);
    return true;
}

bool ParseVec3(const nlohmann::json& v, Vector3f& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error)
{
    float buf[3]{};
    if (!ParseFloatArray(v, buf, 3, minV, maxV, error))
        return false;
    out.Set(buf[0], buf[1], buf[2]);
    return true;
}

bool ParseVec4(const nlohmann::json& v, Vector4f& out,
    std::optional<double> minV, std::optional<double> maxV, std::string& error)
{
    float buf[4]{};
    if (!ParseFloatArray(v, buf, 4, minV, maxV, error))
        return false;
    out.Set(buf[0], buf[1], buf[2], buf[3]);
    return true;
}

bool ParseQuat(const nlohmann::json& v, Quaternionf& out, std::string& error)
{
    float buf[4]{};
    if (!ParseFloatArray(v, buf, 4, std::nullopt, std::nullopt, error))
        return false;
    const float lenSq = buf[0] * buf[0] + buf[1] * buf[1] + buf[2] * buf[2] + buf[3] * buf[3];
    if (lenSq < 1e-8f || !std::isfinite(lenSq))
    {
        error = "Quaternion must be non-zero and finite.";
        return false;
    }
    out.Set(buf[0], buf[1], buf[2], buf[3]);
    out.Normalize();
    return true;
}

bool ParseAABB(const nlohmann::json& v, AABB& out, std::string& error)
{
    if (v.is_null())
    {
        out.Reset();
        return true;
    }
    if (!v.is_object() || !v.contains("min") || !v.contains("max"))
    {
        error = "Expected AABB object with 'min' and 'max' arrays.";
        return false;
    }
    Vector3f lo, hi;
    if (!ParseVec3(v["min"], lo, std::nullopt, std::nullopt, error) ||
        !ParseVec3(v["max"], hi, std::nullopt, std::nullopt, error))
        return false;
    out = AABB(lo, hi);
    return true;
}

} // namespace ReflectionDetail

TypeRegistry& TypeRegistry::Get()
{
    static TypeRegistry instance;
    return instance;
}

void TypeRegistry::Register(const TypeDesc* desc)
{
    if (!desc || desc->name.empty())
        return;
    types_[desc->name] = desc;
}

const TypeDesc* TypeRegistry::Find(std::string_view name) const
{
    const auto it = types_.find(name);
    return it == types_.end() ? nullptr : it->second;
}

std::vector<const TypeDesc*> TypeRegistry::All() const
{
    std::vector<const TypeDesc*> result;
    result.reserve(types_.size());
    for (const auto& [_, desc] : types_)
        result.push_back(desc);
    return result;
}

const EnumDesc& GetRenderVisualizationModeEnum()
{
    static const EnumDesc desc{
        "RenderVisualizationMode",
        {
            {"lit", static_cast<std::int64_t>(RenderVisualizationMode::Lit)},
            {"base-color", static_cast<std::int64_t>(RenderVisualizationMode::BaseColor)},
            {"world-normal", static_cast<std::int64_t>(RenderVisualizationMode::WorldNormal)},
            {"metallic", static_cast<std::int64_t>(RenderVisualizationMode::Metallic)},
            {"roughness", static_cast<std::int64_t>(RenderVisualizationMode::Roughness)},
            {"material-ao", static_cast<std::int64_t>(RenderVisualizationMode::MaterialAO)},
            {"rtao", static_cast<std::int64_t>(RenderVisualizationMode::RTAO)},
            {"combined-ao", static_cast<std::int64_t>(RenderVisualizationMode::CombinedAO)},
            {"emissive", static_cast<std::int64_t>(RenderVisualizationMode::Emissive)},
            {"direct", static_cast<std::int64_t>(RenderVisualizationMode::DirectLighting)},
            {"indirect", static_cast<std::int64_t>(RenderVisualizationMode::IndirectLighting)},
            {"shadow", static_cast<std::int64_t>(RenderVisualizationMode::Shadow)},
            {"slope", static_cast<std::int64_t>(RenderVisualizationMode::WalkableSlope)},
            {"terrain-lod", static_cast<std::int64_t>(RenderVisualizationMode::TerrainLod)},
            {"light-count", static_cast<std::int64_t>(RenderVisualizationMode::LightCount)},
            {"csm-level", static_cast<std::int64_t>(RenderVisualizationMode::CsmLevel)},
            {"csm-blend", static_cast<std::int64_t>(RenderVisualizationMode::CsmBlend)},
            {"lod-heatmap", static_cast<std::int64_t>(RenderVisualizationMode::LodHeatmap)},
        },
    };
    return desc;
}

const TypeDesc& GetBloomSettingsTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<BloomSettings>("BloomSettings", "HDR pyramid bloom settings")
        .Field("enabled", &BloomSettings::enabled).Summary().Default(true)
        .Field("threshold", &BloomSettings::threshold).Range(0.0f, 16.0f).Default(1.0f)
        .Field("soft_knee", &BloomSettings::softKnee).Range(0.0f, 1.0f).Default(0.5f)
        .Field("intensity", &BloomSettings::intensity).Summary().Range(0.0f, 4.0f).Default(0.25f)
        .Field("scatter", &BloomSettings::scatter).Range(0.0f, 1.0f).Default(0.68f)
        .Field("filter_radius", &BloomSettings::filterRadius).Range(0.1f, 4.0f).Default(1.0f)
        .Field("clamp_max", &BloomSettings::clampMax).Range(1.0f, 1024.0f).Default(64.0f)
        .Field("karis_average", &BloomSettings::karisAverage).Default(true)
        .Field("max_mip_count", &BloomSettings::maxMipCount).Range(1.0, 8.0).Default(6u)
        .Field("tint", &BloomSettings::tint).AsColor().Min(0.0f).Default(Vector3f(1.0f, 1.0f, 1.0f))
        .Build();
    return desc;
}

const TypeDesc& GetFogSettingsTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<FogSettings>("FogSettings", "Atmospheric height fog settings")
        .Field("enabled", &FogSettings::enabled).Summary().Default(true)
        .Field("color", &FogSettings::color).AsColor().Min(0.0f).Default(Vector3f(0.68f, 0.78f, 0.90f))
        .Field("density", &FogSettings::density).Summary().Range(0.0f, 1.0f).Default(0.0085f)
        .Field("start_distance", &FogSettings::startDistance).Range(0.0f, 1000.0f).Unit("meters").Default(12.0f)
        .Field("height_falloff", &FogSettings::heightFalloff).Range(0.0f, 2.0f).Default(0.04f)
        .Field("height_base", &FogSettings::heightBase).Unit("meters").Default(0.0f)
        .Field("sky_blend", &FogSettings::skyBlend).Range(0.0f, 1.0f).Default(1.0f)
        .Build();
    return desc;
}

const TypeDesc& GetEnvironmentSettingsTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<EnvironmentSettings>("EnvironmentSettings", "Procedural sky and IBL settings")
        .Field("zenith_color", &EnvironmentSettings::zenithColor).AsColor().Min(0.0f).Default(Vector3f(0.072f, 0.083f, 0.105f))
        .Field("horizon_color", &EnvironmentSettings::horizonColor).AsColor().Min(0.0f).Default(Vector3f(0.045f, 0.052f, 0.066f))
        .Field("ground_color", &EnvironmentSettings::groundColor).AsColor().Min(0.0f).Default(Vector3f(0.022f, 0.025f, 0.032f))
        .Field("sun_direction", &EnvironmentSettings::sunDirection).Default(Vector3f(0.5f, -0.7f, 1.0f))
        .Field("sun_radiance", &EnvironmentSettings::sunRadiance).AsColor().Min(0.0f).Default(Vector3f(4.8f, 4.1f, 3.3f))
        .Field("sun_falloff", &EnvironmentSettings::sunFalloff).Range(0.5f, 256.0f).Default(22.0f)
        .Field("horizon_glow", &EnvironmentSettings::horizonGlow).Range(0.0f, 4.0f).Default(0.0f)
        .Field("studio_lights", &EnvironmentSettings::studioLights).Default(true)
        .Build();
    return desc;
}

const TypeDesc& GetInfiniteGroundSettingsTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<InfiniteGroundSettings>("InfiniteGroundSettings", "Procedural infinite ground plane")
        .Field("primary_color", &InfiniteGroundSettings::primaryColor).AsColor().Min(0.0f)
        .Field("secondary_color", &InfiniteGroundSettings::secondaryColor).AsColor().Min(0.0f)
        .Field("grid_color", &InfiniteGroundSettings::gridColor).AsColor().Min(0.0f)
        .Field("grid_strength", &InfiniteGroundSettings::gridStrength).Range(0.0f, 1.0f).Default(0.75f)
        .Field("metallic", &InfiniteGroundSettings::metallic).Range(0.0f, 1.0f).Default(0.0f)
        .Field("roughness", &InfiniteGroundSettings::roughness).Range(0.02f, 1.0f).Default(0.85f)
        .Field("texture_scale", &InfiniteGroundSettings::textureScale).Range(0.001f, 16.0f).Default(0.125f)
        .Field("texture_blend", &InfiniteGroundSettings::textureBlend).Range(0.0f, 1.0f).Default(0.0f)
        .Build();
    return desc;
}

const TypeDesc& GetRtaoSettingsTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<RtaoSettings>("RtaoSettings", "Ray-traced ambient occlusion settings")
        .Field("enabled", &RtaoSettings::enabled).Summary().Default(true)
        .Field("radius", &RtaoSettings::radius).Range(0.05f, 10.0f).Unit("meters").Default(0.75f)
        .Field("bias", &RtaoSettings::bias).Range(0.0001f, 0.2f).Default(0.008f)
        .Field("intensity", &RtaoSettings::intensity).Summary().Range(0.0f, 4.0f).Default(1.0f)
        .Field("power", &RtaoSettings::power).Range(0.1f, 8.0f).Default(1.35f)
        .Field("samples_per_pixel", &RtaoSettings::samplesPerPixel).Range(1.0, 32.0).Default(4)
        .Field("denoise_enabled", &RtaoSettings::denoiseEnabled).Default(true)
        .Field("denoise_passes", &RtaoSettings::denoisePasses).Range(0.0, 8.0).Default(2)
        .Field("depth_sigma", &RtaoSettings::depthSigma).Range(0.001f, 1.0f).Default(0.02f)
        .Field("normal_sigma", &RtaoSettings::normalSigma).Range(1.0f, 256.0f).Default(64.0f)
        .Build();
    return desc;
}

const TypeDesc& GetRtShadowSettingsTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<RtShadowSettings>("RtShadowSettings", "Ray-traced directional shadow settings")
        .Field("enabled", &RtShadowSettings::enabled).Summary().Default(true)
        .Field("light_angular_radius_deg", &RtShadowSettings::lightAngularRadiusDeg).Range(0.0f, 15.0f).Unit("degrees").Default(1.5f)
        .Field("bias", &RtShadowSettings::bias).Range(0.0001f, 0.2f).Default(0.006f)
        .Field("max_distance", &RtShadowSettings::maxDistance).Range(1.0f, 500.0f).Unit("meters").Default(80.0f)
        .Field("samples_per_pixel", &RtShadowSettings::samplesPerPixel).Range(1.0, 32.0).Default(4)
        .Field("denoise_enabled", &RtShadowSettings::denoiseEnabled).Default(true)
        .Field("denoise_passes", &RtShadowSettings::denoisePasses).Range(0.0, 8.0).Default(2)
        .Field("depth_sigma", &RtShadowSettings::depthSigma).Range(0.001f, 1.0f).Default(0.015f)
        .Field("normal_sigma", &RtShadowSettings::normalSigma).Range(1.0f, 256.0f).Default(64.0f)
        .Build();
    return desc;
}

} // namespace Aurora
