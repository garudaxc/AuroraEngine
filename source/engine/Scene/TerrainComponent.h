#pragma once

#include "Math/Vector.h"
#include "Resource/TextureSource.h"
#include "Scene/AABB.h"
#include "Scene/SceneComponent.h"
#include "tinygltf/json.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

struct TerrainSplatRule
{
    float baseWeight = 0.0f;
    float heightMin = -1000.0f;
    float heightMax = 1000.0f;
    float heightFalloff = 12.0f;
    float slopeMinDeg = 0.0f;
    float slopeMaxDeg = 90.0f;
    float slopeFalloffDeg = 6.0f;
    float concavityBias = 0.0f; // >0 favors valleys/concavities, <0 favors ridges/convexities
    float noiseScale = 0.04f;
    float noiseStrength = 0.20f;
    float weightScale = 1.0f;
};

struct TerrainLayerConfig
{
    std::string name = "layer";
    TextureSourceSpec albedoSource;
    TextureSourceSpec normalSource;
    TextureSourceSpec ormSource;
    TextureSourceSpec heightSource;
    std::string proceduralRecipe; // optional shorthand: grass | soil | gravel | rock | snow | sand
    std::array<float, 3> fallbackAlbedo{0.35f, 0.38f, 0.32f};
    float fallbackRoughness = 0.85f;
    float tileSizeM = 4.0f;
    float heightContrast = 0.16f;
    bool triplanar = false;
    TerrainSplatRule splatRule;
};

struct TerrainMacroConfig
{
    TextureSourceSpec source; // default procedural tileable noise
    float nearScaleM = 19.0f;
    float farScaleM = 79.0f;
    float tintStrength = 0.22f;
    float roughnessStrength = 0.12f;
};

struct TerrainHeightOp
{
    std::string op; // fbm | ridged | voronoi | domain_warp | terrace | thermal_erosion | flatten_disk | stamp_hill | flatten_path | clamp_remap
    std::string blend = "add"; // add | multiply | max | min | mix | set
    float frequency = 0.005f;
    int octaves = 5;
    float lacunarity = 2.0f;
    float gain = 0.5f;
    float amplitude = 30.0f;
    float offset = 0.0f;
    float sharpness = 1.5f;
    float strength = 10.0f;
    float smoothness = 0.2f;
    int steps = 6;
    int iterations = 6;
    float talusAngleDeg = 38.0f;
    Vector2f centerXY = Vector2f::ZERO;
    float radius = 10.0f;
    float falloff = 12.0f;
    float targetHeight = 0.0f;
    float deltaHeight = 15.0f;
    float weight = 0.5f;
    float width = 6.0f;
    float minVal = -20.0f;
    float maxVal = 120.0f;
    float exponent = 1.0f;
    std::uint64_t seedOffset = 0;
    std::vector<Vector2f> pointsXY;
};

struct TerrainSplatOp
{
    std::string op; // paint_disk | paint_path
    int layerIndex = 0; // 0..3
    Vector2f centerXY = Vector2f::ZERO;
    float radius = 8.0f;
    float falloff = 6.0f;
    float width = 4.0f;
    float strength = 1.0f;
    std::vector<Vector2f> pointsXY;
};

struct TerrainFeature
{
    std::string type; // mountain_range | river | road
    std::string mode = "auto";
    std::vector<Vector2f> pointsXY;
    Vector2f startXY = Vector2f::ZERO;
    Vector2f endXY = Vector2f::ZERO;
    bool hasStart = false;
    bool hasEnd = false;
    float width = 4.0f; // full width, in metres
    float shoulder = 1.0f;
    float falloff = 6.0f;
    float maxSlopeDeg = 12.0f;
    float height = 60.0f;
    float leftSlope = 1.0f;  // cross-section exponent
    float rightSlope = 1.0f;
    float depth = 2.0f;
    float thresholdArea = 0.0f;
    int branches = 0;
    int layer = 2;
    int bedLayer = 2;
    int bankLayer = 1;
    std::uint64_t seedOffset = 0;
    bool naturalRiver = false;
};

struct TerrainErosion
{
    int hydraulicIterations = 0;
    int thermalIterations = 0;
    float strength = 0.3f;
    float deposition = 0.45f;
    float talusAngleDeg = 38.0f;
    float thermalStrength = 0.3f;
    int rockLayer = 3;
    int sedimentLayer = 2;
    bool multiFlow = false;
};

struct TerrainRecipe
{
    std::uint64_t revision = 0;
    Vector2f worldOriginXY = Vector2f::ZERO;
    float worldOriginZ = 0.0f;
    Vector2f worldSizeXY{256.0f, 256.0f};
    float minHeight = -20.0f;
    float maxHeight = 120.0f;
    uint32 heightmapResolution = 512;
    uint32 splatmapResolution = 512;
    uint32 layerTextureResolution = 512;
    uint32 patchGridSize = 16;
    float lodDistanceScale = 2.0f;
    float lodMorphStart = 0.65f;
    std::uint64_t seed = 4201;
    std::string preset = "nordic_hills";

    TextureSourceSpec heightSource;
    TextureSourceSpec splatSource;
    std::vector<TerrainHeightOp> heightOps;
    std::vector<TerrainSplatOp> splatOps;
    std::vector<TerrainFeature> features;
    TerrainErosion erosion;
    bool watershed = true;
    bool HasLandforms() const
    {
        // The choice of generator alone must not allocate masks or repaint an imported terrain.
        return !features.empty() || erosion.hydraulicIterations > 0 || erosion.thermalIterations > 0;
    }
    std::array<TerrainLayerConfig, 4> layers;
    TerrainMacroConfig macro;
};

class TerrainComponent final : public SceneComponent
{
public:
    TerrainComponent();

    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    // Visibility, shadow & physics toggles
    bool visible_ = true;
    bool castShadow_ = true;
    bool receiveShadow_ = true;
    bool collisionEnabled_ = true;
    bool wireframe_ = false;

    // Spatial dimensions & LOD config (power-of-two resolutions: 256/512/1024/2048)
    Vector2f worldSizeXY_{256.0f, 256.0f};
    float minHeight_ = -20.0f;
    float maxHeight_ = 120.0f;
    unsigned heightmapResolution_ = 512u;
    unsigned splatmapResolution_ = 512u;
    unsigned layerTextureResolution_ = 512u;
    unsigned patchGridSize_ = 16u;
    float lodDistanceScale_ = 2.0f;
    float lodMorphStart_ = 0.65f;
    float triplanarSlopeMinDeg_ = 30.0f;
    float triplanarSlopeMaxDeg_ = 50.0f;

    // Procedural recipe & unified texture sources (JSON-serialized, lightweight)
    std::uint64_t seed_ = 4201ull;
    std::string preset_ = "nordic_hills"; // flat | nordic_hills | alpine_ridge | canyon | plateau | custom
    std::string landformMode_ = "watershed"; // watershed | classic
    nlohmann::json heightSource_;
    nlohmann::json splatSource_;
    nlohmann::json heightOps_;
    nlohmann::json splatOps_;
    nlohmann::json features_ = nlohmann::json::array();
    nlohmann::json erosion_ = nlohmann::json::object();
    nlohmann::json layers_;
    nlohmann::json macroVariation_;

    // Read-only runtime status populated by TerrainRenderer
    AABB localBounds_;
    float actualMinHeight_ = 0.0f;
    float actualMaxHeight_ = 0.0f;
    std::string buildState_ = "empty";
    float buildProgress_ = 0.0f;
    std::uint32_t visiblePatches_ = 0;
    std::uint64_t renderedTriangles_ = 0;
    std::uint64_t estimatedVramBytes_ = 0;
    std::uint64_t uncompressedEquivalentBytes_ = 0;

    mutable bool terrainDirty_ = true;
    mutable std::uint64_t terrainRevision_ = 1;

    AABB LocalBounds() const;
    void MarkTerrainDirty();
    void UpdateRuntimeBounds(float actualMinZ, float actualMaxZ, float worldOriginZ = 0.0f);

    static nlohmann::json MakeDefaultHeightSource();
    static nlohmann::json MakeDefaultSplatSource();
    static nlohmann::json MakeDefaultLayers();
    static nlohmann::json MakeDefaultMacroVariation();
};

uint32 ClampTerrainPowerOfTwo(unsigned value, uint32 minVal = 64u, uint32 maxVal = 2048u);
bool ParseTerrainRecipe(const TerrainComponent& comp, const Vector3f& nodeWorldPos,
    TerrainRecipe& outRecipe, std::string& error);

} // namespace Aurora
