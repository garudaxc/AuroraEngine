#pragma once

#include "Math/Matrix.h"
#include <cstdint>
#include <memory>
#include <string>

namespace Aurora
{
class IShaderAssetLibrary;
struct FramePixels;
struct SceneViewRequest;

// Vulkan strand renderer. Bind-pose curves with a common point count.
// A point is two float4's: position (metres) + radius, outward normal + pigment gain.
class HairPass
{
public:
    HairPass();
    ~HairPass();
    bool Create(IShaderAssetLibrary& assets, const void* points, unsigned strandCount,
        unsigned pointsPerStrand, std::string& error);
    // Rest points: float4(x,y,z,region), 16 per guide. Bindings: uint2 guide
    // indices + float weight of the second guide + padding, one per strand.
    bool CreateSimulation(const void* rest, const void* bindings, const unsigned* neighbours,
        unsigned guideCount, std::string& error);
    void ResetSimulation(const Matrix4f& head);
    void Tick(const Matrix4f& head, float wind, bool simulate);
    void Reset();
    void Bind(SceneViewRequest& view);
    // Synchronous readback for verification only, outside the timed frame loop.
    bool ReadStats(unsigned& references, unsigned& capacity) const;
    struct MotionStats
    {
        unsigned guides = 0;
        float rootMm = 0, maxTipMm = 0, rmsTipMm = 0, maxStretchPct = 0;
    };
    bool ReadMotionStats(MotionStats& stats) const;
    // Four cumulative transmission layers tiled in row-major order, linear grayscale.
    bool ReadTransmission(unsigned slot, FramePixels& image) const;

    // Stable spot light node IDs. Zero disables a slot. A zero size/step selects
    // projected-size LOD. Larger steps decimate the shadow caster only.
    std::uint64_t shadowLights[2]{};
    unsigned lightMask = 0xffff, shadowMask = 0xffff;
    unsigned shadowLightCount = 2, shadowSize = 0, shadowStep = 0;
    float shadowStrength = .85f, shadowDensity = .65f;
    bool castShadows = true, selfShadows = true, receiveShadows = true, shadowOnly = false;
    struct ShadowStats
    {
        unsigned size = 0, step = 0, lights = 0, updates = 0, reuses = 0;
    };
    ShadowStats GetShadowStats() const;

    float gloss = 0.42f, widthScale = 1.0f, brightness = 1.0f;
    unsigned debugView = 0;

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace Aurora
