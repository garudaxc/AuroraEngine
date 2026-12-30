#include "Core/stdheader.h"
#include "Scene/TerrainComponent.h"
#include "Core/Reflection.h"
#include "Scene/Scene.h"
#include "Scene/SceneNode.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>

namespace Aurora
{
namespace
{

std::atomic<std::uint64_t> gNextTerrainRevision{1};

std::uint64_t AllocateTerrainRevision()
{
    return gNextTerrainRevision.fetch_add(1, std::memory_order_relaxed);
}

std::string ToLowerAscii(std::string_view input)
{
    std::string out(input);
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

Vector2f ReadVec2(const nlohmann::json& j, const Vector2f& fallback)
{
    if (j.is_array() && j.size() >= 2 && j[0].is_number() && j[1].is_number())
        return Vector2f(j[0].get<float>(), j[1].get<float>());
    return fallback;
}

std::array<float, 3> ReadVec3(const nlohmann::json& j, const std::array<float, 3>& fallback)
{
    if (j.is_array() && j.size() >= 3 && j[0].is_number() && j[1].is_number() && j[2].is_number())
        return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
    return fallback;
}

// Reflection patches and raw recipe loads must enforce the same constraints.
using nlohmann::json;

bool ValidateLandformMode(std::string_view mode, std::string& error)
{
    if (mode == "classic" || mode == "watershed")
        return true;
    error = "landform_mode must be classic or watershed.";
    return false;
}

template<typename T>
bool ReadOption(const json& obj, const char* name, T& output, std::string& error,
    std::optional<double> lo = {}, std::optional<double> hi = {})
{
    const auto it = obj.find(name);
    if (it == obj.end() || ReflectionDetail::FieldTraits<T>::FromJson(*it, output, lo, hi, error))
        return true;
    error = std::string(name) + ": " + error;
    return false;
}

bool ParseFeature(const json& obj, TerrainFeature& f, std::string& error)
{
    auto fail = [&](const char* reason) { error = reason; return false; };
    if (!obj.is_object() || !obj.contains("type") || !obj["type"].is_string())
        return fail("Expected a feature object with a string type.");
    f.type = ToLowerAscii(obj["type"].get<std::string>());
    if (f.type != "mountain_range" && f.type != "road" && f.type != "river")
        return fail("Expected mountain_range, road or river.");

    if (obj.contains("points_xy"))
        f.mode = "manual";
    if (!ReadOption(obj, "mode", f.mode, error) || !ReadOption(obj, "seed_offset", f.seedOffset, error))
        return false;
    f.mode = ToLowerAscii(f.mode);
    f.hasStart = obj.contains("start_xy");
    f.hasEnd = obj.contains("end_xy");
    if (f.mode == "manual")
    {
        if (f.hasStart || f.hasEnd || !obj.contains("points_xy") || !obj["points_xy"].is_array() ||
            obj["points_xy"].size() < 2 || obj["points_xy"].size() > 4096)
            return fail("Manual paths require 2..4096 points_xy and no start_xy or end_xy.");
        for (const auto& pt : obj["points_xy"])
        {
            Vector2f p;
            if (!ReflectionDetail::ParseVec2(pt, p, -1.0e7, 1.0e7, error))
            {
                error = "points_xy[" + std::to_string(f.pointsXY.size()) + "]: " + error;
                return false;
            }
            if (!f.pointsXY.empty() && (p - f.pointsXY.back()).LengthSQ() < 1e-8f)
                return fail("Adjacent points_xy must be distinct.");
            f.pointsXY.push_back(p);
        }
    }
    else if (f.mode == "auto")
    {
        if (obj.contains("points_xy"))
            return fail("points_xy requires manual mode.");
        if ((f.type == "road" && f.hasStart != f.hasEnd) ||
            (f.type == "river" && f.hasEnd) || (f.type == "mountain_range" && (f.hasStart || f.hasEnd)))
            return fail("Automatic roads accept paired start_xy/end_xy and rivers accept an optional start_xy.");
        if (!ReadOption(obj, "start_xy", f.startXY, error, -1.0e7, 1.0e7) ||
            !ReadOption(obj, "end_xy", f.endXY, error, -1.0e7, 1.0e7))
            return false;
        if (f.hasEnd && (f.startXY - f.endXY).LengthSQ() < 1e-8f)
            return fail("start_xy and end_xy must be distinct.");
    }
    else
        return fail("mode must be auto or manual.");

    if (f.type == "mountain_range")
    {
        f.width = 120.0f;
        f.layer = 3;
        f.branches = 6;
        if (!ReadOption(obj, "height", f.height, error, 0.01, 6000) ||
            !ReadOption(obj, "left_slope", f.leftSlope, error, 0.25, 4) ||
            !ReadOption(obj, "right_slope", f.rightSlope, error, 0.25, 4) ||
            !ReadOption(obj, "branches", f.branches, error, 0, 32) ||
            !ReadOption(obj, "layer", f.layer, error, 0, 3))
            return false;
    }
    else if (f.type == "river")
    {
        std::string profile = "uniform";
        if (!ReadOption(obj, "profile", profile, error)) return false;
        profile = ToLowerAscii(profile);
        if (profile != "natural" && profile != "uniform")
            return fail("Expected river profile uniform or natural.");
        f.naturalRiver = profile == "natural";
        f.width = 8.0f;
        f.branches = f.mode == "auto" ? 2 : 0;
        if (f.mode == "manual" && (obj.contains("branches") || obj.contains("threshold_area")))
            return fail("River branches and threshold_area require auto mode.");
        if (!ReadOption(obj, "branches", f.branches, error, 0, 32) ||
            !ReadOption(obj, "depth", f.depth, error, 0.01, 6000) ||
            !ReadOption(obj, "threshold_area", f.thresholdArea, error, 0, 8192 * 8192) ||
            !ReadOption(obj, "bed_layer", f.bedLayer, error, 0, 3) ||
            !ReadOption(obj, "bank_layer", f.bankLayer, error, 0, 3))
            return false;
    }
    else if (!ReadOption(obj, "shoulder", f.shoulder, error, 0, 8192) ||
             !ReadOption(obj, "max_slope_deg", f.maxSlopeDeg, error, 0, 89) ||
             !ReadOption(obj, "layer", f.layer, error, 0, 3))
        return false;
    return ReadOption(obj, "width", f.width, error, 0.25, 8192) &&
           ReadOption(obj, "falloff", f.falloff, error, 0, 8192);
}

bool ParseFeatures(const json& doc, std::vector<TerrainFeature>& out, std::string& error)
{
    if (!doc.is_array() || doc.size() > 128)
    {
        error = "features must be an array of at most 128 items.";
        return false;
    }
    for (const auto& obj : doc)
    {
        TerrainFeature f;
        if (!ParseFeature(obj, f, error))
        {
            error = "features[" + std::to_string(out.size()) + "]: " + error;
            return false;
        }
        out.push_back(std::move(f));
    }
    return true;
}

bool ParseErosion(const json& doc, TerrainErosion& erosion, std::string& error)
{
    if (!doc.is_object())
    {
        error = "erosion must be an object.";
        return false;
    }
    for (const char* name : {"hydraulic", "thermal"})
    {
        if (!doc.contains(name))
            continue;
        const auto& params = doc[name];
        const bool hydraulic = std::string_view(name) == "hydraulic";
        bool enabled = true;
        int iterations = hydraulic ? 8 : 4;
        if (!params.is_object())
        {
            error = std::string("erosion.") + name + " must be an object.";
            return false;
        }
        if (hydraulic)
        {
            std::string routing = "d8";
            if (!ReadOption(params, "routing", routing, error)) return false;
            routing = ToLowerAscii(routing);
            if (routing != "mfd" && routing != "d8")
            {
                error = "Expected erosion.hydraulic.routing d8 or mfd.";
                return false;
            }
            erosion.multiFlow = routing == "mfd";
        }
        if (!ReadOption(params, "enabled", enabled, error) ||
            !ReadOption(params, "iterations", iterations, error, 1, 64) ||
            !ReadOption(params, "strength", hydraulic ? erosion.strength : erosion.thermalStrength,
                error, 0, hydraulic ? 1.0 : 0.5) ||
            (hydraulic && !ReadOption(params, "deposition", erosion.deposition, error, 0, 1)) ||
            (!hydraulic && !ReadOption(params, "talus_angle_deg", erosion.talusAngleDeg, error, 1, 89)))
        {
            error = std::string("erosion.") + name + "." + error;
            return false;
        }
        if (enabled)
            (hydraulic ? erosion.hydraulicIterations : erosion.thermalIterations) = iterations;
    }
    return ReadOption(doc, "rock_layer", erosion.rockLayer, error, 0, 3) &&
           ReadOption(doc, "sediment_layer", erosion.sedimentLayer, error, 0, 3);
}

void ParseLayerChannelOrFallback(const nlohmann::json& texturesObj, const char* key,
    TextureChannelRole role, const std::array<float, 4>& constantFallback,
    const std::string& surfaceAsset, const std::string& proceduralRecipe,
    TextureSourceSpec& outSpec, std::string& error)
{
    if (texturesObj.is_object() && texturesObj.contains(key) && !texturesObj[key].is_null())
    {
        if (ParseTextureSourceSpec(texturesObj[key], outSpec, error))
        {
            if (outSpec.kind == TextureSourceKind::CatalogAsset)
                outSpec.channel = role;
            return;
        }
    }
    if (!surfaceAsset.empty())
    {
        outSpec = TextureSourceSpec{};
        outSpec.kind = TextureSourceKind::CatalogAsset;
        outSpec.assetId = surfaceAsset;
        outSpec.channel = role;
        outSpec.constantValue = constantFallback;
        return;
    }
    if (!proceduralRecipe.empty())
    {
        outSpec = TextureSourceSpec{};
        outSpec.kind = TextureSourceKind::Procedural;
        outSpec.proceduralRecipe = proceduralRecipe;
        outSpec.channel = role;
        outSpec.constantValue = constantFallback;
        return;
    }
    outSpec = TextureSourceSpec{};
    outSpec.kind = TextureSourceKind::Constant;
    outSpec.channel = role;
    outSpec.constantValue = constantFallback;
}

} // namespace

uint32 ClampTerrainPowerOfTwo(unsigned value, uint32 minVal, uint32 maxVal)
{
    const uint32 clamped = std::clamp(static_cast<uint32>(value), minVal, maxVal);
    uint32 p = minVal;
    while (p < clamped && (p << 1) <= maxVal)
        p <<= 1;
    // Choose nearest power of two between p/2 and p
    if (p > minVal)
    {
        const uint32 prev = p >> 1;
        if ((clamped - prev) < (p - clamped))
            return prev;
    }
    return p;
}

nlohmann::json TerrainComponent::MakeDefaultHeightSource()
{
    return nlohmann::json{{"kind", "procedural"}};
}

nlohmann::json TerrainComponent::MakeDefaultSplatSource()
{
    return nlohmann::json{{"kind", "procedural"}};
}

nlohmann::json TerrainComponent::MakeDefaultLayers()
{
    return nlohmann::json::array({
        nlohmann::json{
            {"name", "meadow_grass"},
            {"procedural_recipe", "grass"},
            {"fallback_albedo", {0.20f, 0.30f, 0.14f}},
            {"fallback_roughness", 0.85f},
            {"tile_size_m", 4.0f},
            {"height_contrast", 0.16f},
            {"triplanar", false},
            {"splat_rule", {
                {"base_weight", 1.0f},
                {"height_range", {-20.0f, 55.0f}},
                {"height_falloff", 14.0f},
                {"slope_range_deg", {0.0f, 30.0f}},
                {"slope_falloff_deg", 7.0f},
                {"concavity_bias", 0.0f},
                {"noise_scale", 0.04f},
                {"noise_strength", 0.25f},
            }},
        },
        nlohmann::json{
            {"name", "forest_soil"},
            {"procedural_recipe", "soil"},
            {"fallback_albedo", {0.18f, 0.14f, 0.10f}},
            {"fallback_roughness", 0.90f},
            {"tile_size_m", 3.5f},
            {"height_contrast", 0.14f},
            {"triplanar", false},
            {"splat_rule", {
                {"base_weight", 0.0f},
                {"height_range", {-20.0f, 40.0f}},
                {"height_falloff", 10.0f},
                {"slope_range_deg", {6.0f, 36.0f}},
                {"slope_falloff_deg", 6.0f},
                {"concavity_bias", 0.55f},
                {"noise_scale", 0.055f},
                {"noise_strength", 0.35f},
            }},
        },
        nlohmann::json{
            {"name", "scree_gravel"},
            {"procedural_recipe", "gravel"},
            {"fallback_albedo", {0.34f, 0.33f, 0.30f}},
            {"fallback_roughness", 0.86f},
            {"tile_size_m", 3.0f},
            {"height_contrast", 0.18f},
            {"triplanar", false},
            {"splat_rule", {
                {"base_weight", 0.0f},
                {"height_range", {18.0f, 120.0f}},
                {"height_falloff", 12.0f},
                {"slope_range_deg", {16.0f, 46.0f}},
                {"slope_falloff_deg", 6.0f},
                {"concavity_bias", -0.25f},
                {"noise_scale", 0.07f},
                {"noise_strength", 0.30f},
            }},
        },
        nlohmann::json{
            {"name", "cliff_granite"},
            {"procedural_recipe", "rock"},
            {"fallback_albedo", {0.26f, 0.27f, 0.29f}},
            {"fallback_roughness", 0.78f},
            {"tile_size_m", 6.0f},
            {"height_contrast", 0.20f},
            {"triplanar", true},
            {"splat_rule", {
                {"base_weight", 0.0f},
                {"height_range", {-20.0f, 120.0f}},
                {"height_falloff", 10.0f},
                {"slope_range_deg", {28.0f, 90.0f}},
                {"slope_falloff_deg", 7.0f},
                {"concavity_bias", -0.35f},
                {"noise_scale", 0.05f},
                {"noise_strength", 0.18f},
            }},
        },
    });
}

nlohmann::json TerrainComponent::MakeDefaultMacroVariation()
{
    return nlohmann::json{
        {"source", {{"kind", "procedural"}}},
        {"near_scale_m", 19.0f},
        {"far_scale_m", 79.0f},
        {"tint_strength", 0.22f},
        {"roughness_strength", 0.12f},
    };
}

TerrainComponent::TerrainComponent()
    : heightSource_(MakeDefaultHeightSource()),
      splatSource_(MakeDefaultSplatSource()),
      heightOps_(nlohmann::json::array()),
      splatOps_(nlohmann::json::array()),
      layers_(MakeDefaultLayers()),
      macroVariation_(MakeDefaultMacroVariation()),
      terrainRevision_(AllocateTerrainRevision())
{
    UpdateRuntimeBounds(minHeight_, maxHeight_);
}

AABB TerrainComponent::LocalBounds() const
{
    if (localBounds_.vMin.x <= localBounds_.vMax.x)
        return localBounds_;
    const float hx = (std::max)(1.0f, worldSizeXY_.x * 0.5f);
    const float hy = (std::max)(1.0f, worldSizeXY_.y * 0.5f);
    return AABB(Vector3f(-hx, -hy, minHeight_), Vector3f(hx, hy, maxHeight_));
}

void TerrainComponent::MarkTerrainDirty()
{
    terrainDirty_ = true;
    terrainRevision_ = AllocateTerrainRevision();
    buildState_ = "empty";
    buildProgress_ = 0.0f;
    localBounds_.Reset();
    MarkSceneDirty("terrain.changed");
}

void TerrainComponent::UpdateRuntimeBounds(float actualMinZ, float actualMaxZ, float worldOriginZ)
{
    actualMinHeight_ = actualMinZ;
    actualMaxHeight_ = actualMaxZ;
    const float hx = (std::max)(1.0f, worldSizeXY_.x * 0.5f);
    const float hy = (std::max)(1.0f, worldSizeXY_.y * 0.5f);
    const float loZ = (std::min)(actualMinZ, actualMaxZ) - worldOriginZ;
    const float hiZ = (std::max)(actualMinZ, actualMaxZ) - worldOriginZ;
    localBounds_ = AABB(Vector3f(-hx, -hy, loZ), Vector3f(hx, hy, hiZ));
    if (Scene* scene = OwnerScene())
    {
        if (Owner())
            scene->MarkSpatialDirty(Owner()->Id());
    }
}

const TypeDesc& TerrainComponent::StaticTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<TerrainComponent>(
        "Terrain", "Quadtree CDLOD terrain with declarative procedural/external heightmap, 4-layer PBR splatting, and async block compression")
        .Field("enabled", &TerrainComponent::enabled_).Summary().Default(true)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("visible", &TerrainComponent::visible_).Summary().Default(true)
        .Field("cast_shadow", &TerrainComponent::castShadow_).Default(true)
        .Field("receive_shadow", &TerrainComponent::receiveShadow_).Default(true)
        .Field("collision_enabled", &TerrainComponent::collisionEnabled_).Summary().Default(true)
        .Field("wireframe", &TerrainComponent::wireframe_).Default(false)
        .Field("world_size_xy", &TerrainComponent::worldSizeXY_).Summary().Unit("meters")
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("min_height", &TerrainComponent::minHeight_).Summary().Unit("meters").Range(-2000.0, 2000.0).Default(-20.0f)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("max_height", &TerrainComponent::maxHeight_).Summary().Unit("meters").Range(-2000.0, 4000.0).Default(120.0f)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("heightmap_resolution", &TerrainComponent::heightmapResolution_).Summary().Range(64, 2048).Default(512u)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("splatmap_resolution", &TerrainComponent::splatmapResolution_).Range(64, 2048).Default(512u)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("layer_texture_resolution", &TerrainComponent::layerTextureResolution_).Range(64, 2048).Default(512u)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("patch_grid_size", &TerrainComponent::patchGridSize_).Range(8, 32).Default(16u)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("lod_distance_scale", &TerrainComponent::lodDistanceScale_).Range(0.5, 8.0).Default(2.0f)
        .Field("lod_morph_start", &TerrainComponent::lodMorphStart_).Range(0.25, 0.95).Default(0.65f)
        .Field("triplanar_slope_min_deg", &TerrainComponent::triplanarSlopeMinDeg_).Range(5.0, 85.0).Default(30.0f)
        .Field("triplanar_slope_max_deg", &TerrainComponent::triplanarSlopeMaxDeg_).Range(10.0, 89.0).Default(50.0f)
        .Field("seed", &TerrainComponent::seed_).Summary().Default(std::uint64_t{4201})
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("preset", &TerrainComponent::preset_).Summary().Default(std::string("nordic_hills"))
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("landform_mode", &TerrainComponent::landformMode_).Summary().Default(std::string("watershed"))
            .Help("Use watershed generation by default. Select classic to compare landforms.")
            .Validate([](const FieldDesc&, const json& value, std::string& error) {
                std::string mode;
                return ReflectionDetail::ParseString(value, mode, error) && ValidateLandformMode(mode, error);
            })
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("height_source", &TerrainComponent::heightSource_)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("splat_source", &TerrainComponent::splatSource_)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("height_ops", &TerrainComponent::heightOps_)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("splat_ops", &TerrainComponent::splatOps_)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("features", &TerrainComponent::features_)
            .Help("Array of mountain_range, river or road features. Use world-space points_xy or mode auto. River profile: uniform or natural.")
            .Validate([](const FieldDesc&, const json& value, std::string& error) {
                std::vector<TerrainFeature> parsed;
                return ParseFeatures(value, parsed, error);
            })
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("erosion", &TerrainComponent::erosion_)
            .Help("Hydraulic (routing d8 or mfd) and thermal erosion profiles and rock_layer/sediment_layer material indices.")
            .Validate([](const FieldDesc&, const json& value, std::string& error) {
                TerrainErosion parsed;
                return ParseErosion(value, parsed, error);
            })
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("layers", &TerrainComponent::layers_)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("macro_variation", &TerrainComponent::macroVariation_)
            .OnChanged([](TerrainComponent& c) { c.MarkTerrainDirty(); })
        .Field("actual_min_height", &TerrainComponent::actualMinHeight_).Summary().ReadOnly().Unit("meters")
        .Field("actual_max_height", &TerrainComponent::actualMaxHeight_).Summary().ReadOnly().Unit("meters")
        .Field("build_state", &TerrainComponent::buildState_).Summary().ReadOnly()
        .Field("build_progress", &TerrainComponent::buildProgress_).Summary().ReadOnly()
        .Field("visible_patches", &TerrainComponent::visiblePatches_).ReadOnly()
        .Field("rendered_triangles", &TerrainComponent::renderedTriangles_).ReadOnly()
        .Field("estimated_vram_bytes", &TerrainComponent::estimatedVramBytes_).ReadOnly()
        .Field("uncompressed_equivalent_bytes", &TerrainComponent::uncompressedEquivalentBytes_).ReadOnly()
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> TerrainComponent::Clone() const
{
    auto copy = std::make_unique<TerrainComponent>(*this);
    copy->terrainDirty_ = true;
    copy->terrainRevision_ = AllocateTerrainRevision();
    return copy;
}

bool ParseTerrainRecipe(const TerrainComponent& comp, const Vector3f& nodeWorldPos,
    TerrainRecipe& outRecipe, std::string& error)
{
    error.clear();
    outRecipe = TerrainRecipe{};
    outRecipe.revision = comp.terrainRevision_;
    outRecipe.worldOriginXY = Vector2f(nodeWorldPos.x, nodeWorldPos.y);
    outRecipe.worldOriginZ = nodeWorldPos.z;
    outRecipe.worldSizeXY = Vector2f(
        std::clamp(comp.worldSizeXY_.x, 16.0f, 8192.0f),
        std::clamp(comp.worldSizeXY_.y, 16.0f, 8192.0f));
    outRecipe.minHeight = comp.minHeight_;
    outRecipe.maxHeight = (std::max)(comp.minHeight_ + 1.0f, comp.maxHeight_);
    outRecipe.heightmapResolution = ClampTerrainPowerOfTwo(comp.heightmapResolution_, 64u, 2048u);
    outRecipe.splatmapResolution = ClampTerrainPowerOfTwo(comp.splatmapResolution_, 64u, 2048u);
    outRecipe.layerTextureResolution = ClampTerrainPowerOfTwo(comp.layerTextureResolution_, 64u, 2048u);
    outRecipe.patchGridSize = comp.patchGridSize_ >= 24u ? 32u : (comp.patchGridSize_ <= 12u ? 8u : 16u);
    outRecipe.lodDistanceScale = std::clamp(comp.lodDistanceScale_, 0.5f, 8.0f);
    outRecipe.lodMorphStart = std::clamp(comp.lodMorphStart_, 0.25f, 0.95f);
    outRecipe.seed = comp.seed_;
    outRecipe.preset = ToLowerAscii(comp.preset_.empty() ? "nordic_hills" : comp.preset_);
    if (!ValidateLandformMode(comp.landformMode_, error) ||
        !ParseFeatures(comp.features_, outRecipe.features, error) ||
        !ParseErosion(comp.erosion_, outRecipe.erosion, error))
        return false;
    outRecipe.watershed = comp.landformMode_ == "watershed";

    if (!comp.heightSource_.is_null() && !comp.heightSource_.empty())
    {
        if (!ParseTextureSourceSpec(comp.heightSource_, outRecipe.heightSource, error))
            return false;
    }
    else
    {
        outRecipe.heightSource.kind = TextureSourceKind::Procedural;
    }

    if (!comp.splatSource_.is_null() && !comp.splatSource_.empty())
    {
        if (!ParseTextureSourceSpec(comp.splatSource_, outRecipe.splatSource, error))
            return false;
    }
    else
    {
        outRecipe.splatSource.kind = TextureSourceKind::Procedural;
    }

    if (comp.heightOps_.is_array())
    {
        for (const auto& item : comp.heightOps_)
        {
            if (!item.is_object())
                continue;
            TerrainHeightOp op;
            op.op = ToLowerAscii(item.value("op", ""));
            if (op.op.empty())
                continue;
            op.blend = ToLowerAscii(item.value("blend", "add"));
            op.frequency = item.value("frequency", op.frequency);
            op.octaves = std::clamp(item.value("octaves", op.octaves), 1, 10);
            op.lacunarity = std::clamp(item.value("lacunarity", op.lacunarity), 1.1f, 4.0f);
            op.gain = std::clamp(item.value("gain", op.gain), 0.1f, 0.95f);
            op.amplitude = item.value("amplitude", op.amplitude);
            op.offset = item.value("offset", op.offset);
            op.sharpness = std::clamp(item.value("sharpness", op.sharpness), 0.5f, 4.0f);
            op.strength = item.value("strength", op.strength);
            op.smoothness = std::clamp(item.value("smoothness", op.smoothness), 0.01f, 1.0f);
            op.steps = std::clamp(item.value("steps", op.steps), 2, 64);
            op.iterations = std::clamp(item.value("iterations", op.iterations), 1, 64);
            op.talusAngleDeg = std::clamp(item.value("talus_angle_deg", op.talusAngleDeg), 10.0f, 80.0f);
            if (item.contains("center_xy"))
                op.centerXY = ReadVec2(item["center_xy"], Vector2f::ZERO);
            op.radius = (std::max)(0.1f, item.value("radius", op.radius));
            op.falloff = (std::max)(0.0f, item.value("falloff", op.falloff));
            op.targetHeight = item.value("target_height", op.targetHeight);
            op.deltaHeight = item.value("delta_height", op.deltaHeight);
            op.weight = std::clamp(item.value("weight", op.weight), 0.0f, 1.0f);
            op.width = (std::max)(0.25f, item.value("width", op.width));
            op.minVal = item.value("min", op.minVal);
            op.maxVal = item.value("max", op.maxVal);
            op.exponent = std::clamp(item.value("exponent", op.exponent), 0.1f, 8.0f);
            op.seedOffset = item.value("seed_offset", std::uint64_t{0});
            if (item.contains("points_xy") && item["points_xy"].is_array())
            {
                for (const auto& pt : item["points_xy"])
                    op.pointsXY.push_back(ReadVec2(pt, Vector2f::ZERO));
            }
            outRecipe.heightOps.push_back(std::move(op));
        }
    }

    if (comp.splatOps_.is_array())
    {
        for (const auto& item : comp.splatOps_)
        {
            if (!item.is_object())
                continue;
            TerrainSplatOp op;
            op.op = ToLowerAscii(item.value("op", ""));
            if (op.op.empty())
                continue;
            op.layerIndex = std::clamp(item.value("layer", 0), 0, 3);
            if (item.contains("center_xy"))
                op.centerXY = ReadVec2(item["center_xy"], Vector2f::ZERO);
            op.radius = (std::max)(0.1f, item.value("radius", op.radius));
            op.falloff = (std::max)(0.0f, item.value("falloff", op.falloff));
            op.width = (std::max)(0.25f, item.value("width", op.width));
            op.strength = std::clamp(item.value("strength", op.strength), 0.0f, 1.0f);
            if (item.contains("points_xy") && item["points_xy"].is_array())
            {
                for (const auto& pt : item["points_xy"])
                    op.pointsXY.push_back(ReadVec2(pt, Vector2f::ZERO));
            }
            outRecipe.splatOps.push_back(std::move(op));
        }
    }

    const nlohmann::json defaultLayers = TerrainComponent::MakeDefaultLayers();
    for (std::size_t i = 0; i < 4; ++i)
    {
        const nlohmann::json& src = (comp.layers_.is_array() && i < comp.layers_.size() && comp.layers_[i].is_object())
            ? comp.layers_[i]
            : defaultLayers[i];
        auto& dst = outRecipe.layers[i];
        dst.name = src.value("name", "layer_" + std::to_string(i));
        dst.fallbackAlbedo = ReadVec3(src.value("fallback_albedo", nlohmann::json{}), {0.35f, 0.35f, 0.35f});
        dst.fallbackRoughness = std::clamp(src.value("fallback_roughness", 0.85f), 0.05f, 1.0f);
        dst.tileSizeM = std::clamp(src.value("tile_size_m", 4.0f), 0.25f, 256.0f);
        dst.heightContrast = std::clamp(src.value("height_contrast", 0.16f), 0.02f, 1.0f);
        dst.triplanar = src.value("triplanar", i == 3);

        const std::string surfaceAsset = src.value("surface_asset", "");
        dst.proceduralRecipe = ToLowerAscii(src.value("procedural_recipe", ""));
        const nlohmann::json& texturesObj = (src.contains("textures") && src["textures"].is_object())
            ? src["textures"] : src;

        std::string chErr;
        ParseLayerChannelOrFallback(texturesObj, "albedo", TextureChannelRole::Albedo,
            {dst.fallbackAlbedo[0], dst.fallbackAlbedo[1], dst.fallbackAlbedo[2], 1.0f},
            surfaceAsset, dst.proceduralRecipe, dst.albedoSource, chErr);
        if (!chErr.empty()) { error = dst.name + ".albedo: " + chErr; return false; }
        ParseLayerChannelOrFallback(texturesObj, "normal", TextureChannelRole::Normal,
            {0.5f, 0.5f, 1.0f, 1.0f},
            surfaceAsset, dst.proceduralRecipe, dst.normalSource, chErr);
        if (!chErr.empty()) { error = dst.name + ".normal: " + chErr; return false; }
        ParseLayerChannelOrFallback(texturesObj, "orm", TextureChannelRole::Orm,
            {1.0f, dst.fallbackRoughness, 0.0f, 1.0f},
            surfaceAsset, dst.proceduralRecipe, dst.ormSource, chErr);
        if (!chErr.empty()) { error = dst.name + ".orm: " + chErr; return false; }
        ParseLayerChannelOrFallback(texturesObj, "height", TextureChannelRole::Height,
            {0.5f, 0.5f, 0.5f, 1.0f},
            surfaceAsset, dst.proceduralRecipe, dst.heightSource, chErr);
        if (!chErr.empty()) { error = dst.name + ".height: " + chErr; return false; }

        if (src.contains("splat_rule") && src["splat_rule"].is_object())
        {
            const auto& r = src["splat_rule"];
            dst.splatRule.baseWeight = std::clamp(r.value("base_weight", i == 0 ? 1.0f : 0.0f), 0.0f, 1.0f);
            if (r.contains("height_range") && r["height_range"].is_array() && r["height_range"].size() >= 2)
            {
                dst.splatRule.heightMin = r["height_range"][0].get<float>();
                dst.splatRule.heightMax = r["height_range"][1].get<float>();
            }
            dst.splatRule.heightFalloff = (std::max)(0.5f, r.value("height_falloff", 12.0f));
            if (r.contains("slope_range_deg") && r["slope_range_deg"].is_array() && r["slope_range_deg"].size() >= 2)
            {
                dst.splatRule.slopeMinDeg = r["slope_range_deg"][0].get<float>();
                dst.splatRule.slopeMaxDeg = r["slope_range_deg"][1].get<float>();
            }
            dst.splatRule.slopeFalloffDeg = (std::max)(0.5f, r.value("slope_falloff_deg", 6.0f));
            dst.splatRule.concavityBias = std::clamp(r.value("concavity_bias", 0.0f), -2.0f, 2.0f);
            dst.splatRule.noiseScale = (std::max)(0.001f, r.value("noise_scale", 0.04f));
            dst.splatRule.noiseStrength = std::clamp(r.value("noise_strength", 0.25f), 0.0f, 1.0f);
            dst.splatRule.weightScale = (std::max)(0.0f, r.value("weight_scale", 1.0f));
        }
        else
        {
            dst.splatRule.baseWeight = (i == 0) ? 1.0f : 0.0f;
        }
    }

    if (comp.macroVariation_.is_object())
    {
        const auto& m = comp.macroVariation_;
        outRecipe.macro.nearScaleM = (std::max)(1.0f, m.value("near_scale_m", 19.0f));
        outRecipe.macro.farScaleM = (std::max)(2.0f, m.value("far_scale_m", 79.0f));
        outRecipe.macro.tintStrength = std::clamp(m.value("tint_strength", 0.22f), 0.0f, 0.8f);
        outRecipe.macro.roughnessStrength = std::clamp(m.value("roughness_strength", 0.12f), 0.0f, 0.5f);
        if (m.contains("source") && !m["source"].is_null())
        {
            if (!ParseTextureSourceSpec(m["source"], outRecipe.macro.source, error))
                return false;
        }
        else
        {
            outRecipe.macro.source.kind = TextureSourceKind::Procedural;
        }
    }
    else
    {
        outRecipe.macro.source.kind = TextureSourceKind::Procedural;
    }

    return true;
}

} // namespace Aurora
