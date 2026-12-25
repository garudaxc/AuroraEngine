#pragma once

#include "Render/MeshGen/MeshGenTypes.h"
#include "Render/MeshGen/Sdf2D.h"

#include <cstdint>
#include <memory>
#include <string>

namespace Aurora::MeshGen
{

class Height2DNode
{
public:
    virtual ~Height2DNode() = default;
    virtual float Eval(const Vector2f& xy) const = 0;
    virtual float MinVal() const { return 0.0f; }
    virtual float MaxVal() const { return 1.0f; }
    virtual float Lipschitz() const { return 1.0f; }
};

using Height2DPtr = std::shared_ptr<const Height2DNode>;

// Height sources
Height2DPtr MakeNoiseHeight(float frequency, std::uint64_t seed = 0);
Height2DPtr MakeFbmHeight(float frequency, int octaves = 5, float lacunarity = 2.0f, float gain = 0.5f, std::uint64_t seed = 0);
Height2DPtr MakeRidgedHeight(float frequency, int octaves = 5, float lacunarity = 2.0f, float gain = 0.5f, std::uint64_t seed = 0);
Height2DPtr MakeVoronoiHeight(float frequency, float jitter = 1.0f, bool edges = false, std::uint64_t seed = 0);
Height2DPtr MakeRampHeight(const Vector2f& direction, float start, float end, float low = 0.0f, float high = 1.0f);
Height2DPtr MakeRadialHeight(const Vector2f& center, float radius, float peak = 1.0f, float falloff = 2.0f);
Height2DPtr MakeSdf2DHeight(Sdf2DPtr profile, float height = 1.0f, float bevel = 0.1f, bool invert = false);

// Modifiers & blending
enum class HeightBlendOp : std::uint8_t
{
    Add,
    Multiply,
    Max,
    Min,
    Mix,
};

Height2DPtr MakeWarpHeight(Height2DPtr source, Height2DPtr fieldX, Height2DPtr fieldY, float strength = 0.25f);
Height2DPtr MakeTerraceHeight(Height2DPtr source, int steps = 6, float smoothness = 0.15f);
Height2DPtr MakeClampHeight(Height2DPtr source, float minVal, float maxVal);
Height2DPtr MakeRemapHeight(Height2DPtr source, float inMin, float inMax, float outMin, float outMax, float exponent = 1.0f);
Height2DPtr MakeBlendHeight(Height2DPtr a, Height2DPtr b, HeightBlendOp mode, float weight = 0.5f);

bool BuildHeightfieldMesh(const Height2DNode& height,
    const Vector2f& sizeXY,
    std::uint32_t resX,
    std::uint32_t resY,
    float baseZ,
    float scaleZ,
    bool solidBottom,
    float bottomZ,
    const std::string& materialSlot,
    float uvWorldScale,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error);

} // namespace Aurora::MeshGen
