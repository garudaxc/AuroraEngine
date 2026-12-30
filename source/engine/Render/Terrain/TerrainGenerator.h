#pragma once

#include "Math/Vector.h"
#include "Scene/TerrainComponent.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace Aurora
{

struct TerrainSampleResult
{
    bool inside = false;
    float height = 0.0f;
    Vector3f normal{0.0f, 0.0f, 1.0f};
    float slopeDeg = 0.0f;
    std::array<float, 4> splatWeights{1.0f, 0.0f, 0.0f, 0.0f};
    int dominantLayer = 0;
};

struct TerrainProfile
{
    std::string type;
    size_t featureIndex = 0;
    std::vector<Vector3f> points; // world XYZ, river reference surface or road grade
    float width = 0.0f;
    float depth = 0.0f;
    std::vector<float> sectionScales, depthScales; // independent station multipliers for natural rivers
};

// Shared CPU height/splat representation synchronized between GPU CDLOD rendering and physics.
// heightMeters contains the decoded R16 vertices. CPU queries use the same diagonal as Jolt.
struct TerrainCpuField
{
    uint32 resolution = 0;
    Vector2f worldOriginXY = Vector2f::ZERO;
    float worldOriginZ = 0.0f;
    Vector2f worldSizeXY{256.0f, 256.0f};
    float minHeight = -20.0f;
    float maxHeight = 120.0f;
    float actualMinZ = 0.0f;
    float actualMaxZ = 0.0f;

    std::vector<uint16_t> heightUnorm16; // row-major [iy * resolution + ix]
    std::vector<float> heightMeters;     // exact world Z = worldOriginZ + minHeight + (u16/65535)*(maxHeight-minHeight)

    uint32 splatResolution = 0;
    std::vector<uint8_t> splatRgba8;     // optional cached CPU splatmap [sy * splatResolution + sx] * 4
    std::map<std::string, std::vector<uint8_t>> masks; // unnormalized relative to each other, height grid
    std::vector<uint8_t> featureLayers; // two bits each for mountain, riverbed, bank and road
    std::vector<uint8_t> riverCover, riverGravel; // optional alluvial cover and its gravel fraction
    std::vector<TerrainProfile> paths;
    std::map<std::string, double> timingsMs;
    float SampleMask(const std::string& name, float x, float y) const;

    bool IsValid() const
    {
        return resolution >= 2 &&
            heightUnorm16.size() == static_cast<size_t>(resolution) * resolution &&
            heightMeters.size() == heightUnorm16.size();
    }

    Vector2f WorldMinXY() const { return worldOriginXY - worldSizeXY * 0.5f; }
    Vector2f WorldMaxXY() const { return worldOriginXY + worldSizeXY * 0.5f; }
    float CellSizeX() const { return resolution > 1 ? worldSizeXY.x / static_cast<float>(resolution - 1u) : 1.0f; }
    float CellSizeY() const { return resolution > 1 ? worldSizeXY.y / static_cast<float>(resolution - 1u) : 1.0f; }

    bool ContainsWorldXY(float worldX, float worldY) const;
    float SampleHeight(float worldX, float worldY) const;
    Vector3f SampleNormal(float worldX, float worldY) const;
    float SampleSlopeDeg(float worldX, float worldY) const;
    std::array<float, 4> SampleSplatWeights(float worldX, float worldY) const;
    TerrainSampleResult SampleAll(float worldX, float worldY) const;
};

// Expands built-in preset ops when recipe.heightOps is empty and preset != "custom".
std::vector<TerrainHeightOp> ResolveEffectiveHeightOps(const TerrainRecipe& recipe);

// Shared source loading for the renderer, Agent and physics fallback. An explicit source
// must load successfully before the non-destructive height/paint operations are applied.
bool GenerateTerrainHeightFieldFromSource(const TerrainRecipe& recipe, TerrainCpuField& outField,
    std::atomic<bool>* cancelFlag, std::string& error);
bool GenerateTerrainSplatFromSource(const TerrainRecipe& recipe, TerrainCpuField& field,
    std::atomic<bool>* cancelFlag, std::string& error);
std::shared_ptr<const TerrainCpuField> BuildSharedTerrainField(const TerrainRecipe& recipe,
    std::atomic<bool>* cancelFlag, std::string& error);

// Deterministic CPU heightfield generation (supports optional external R16_UNORM base payload).
bool GenerateTerrainHeightField(const TerrainRecipe& recipe,
    const TextureMipPayload* externalBaseHeight,
    TerrainCpuField& outField,
    std::atomic<bool>* cancelFlag,
    std::string& error);

// Deterministic 4-layer splatmap generation from quantized heightfield (supports optional external RGBA8 base).
bool GenerateTerrainSplatRgba8(const TerrainRecipe& recipe,
    const TerrainCpuField& heightField,
    const TextureMipPayload* externalBaseSplat,
    std::vector<uint8_t>& outRgba8,
    std::atomic<bool>* cancelFlag,
    std::string& error);

// Generates tileable low-frequency multi-octave macro variation noise (RGBA8 grayscale).
void GenerateMacroVariationRgba8(uint32 resolution, std::uint64_t seed, std::vector<uint8_t>& outRgba8);

// Generates deterministic tileable procedural PBR terrain layer textures on CPU
// (used when a layer selects procedural_recipe without an external GPU TextureGenerator).
bool GenerateProceduralTerrainLayerChannel(const TerrainLayerConfig& layer,
    TextureChannelRole channel,
    uint32 resolution,
    std::uint64_t seed,
    std::vector<uint8_t>& outRgba8,
    std::atomic<bool>* cancelFlag);

} // namespace Aurora
