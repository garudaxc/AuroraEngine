#pragma once

#include "Math/Vector.h"
#include "tinygltf/json.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Aurora
{
// Compiled, device-independent version of a version 1 effect definition.
// Distances in metres, times in seconds, angular values in degrees.
struct EffectLayer
{
    enum class Shape { Point, Ring, Sphere, Box };
    enum class Mode { Billboard, Velocity, Plane };
    using Curve = std::vector<std::pair<float, float>>;
    std::string id;
    unsigned salt = 0; // Stable hash of id, independent of layer order.
    double start = 0, duration = 1, rate = 0;
    unsigned burst = 0;
    double lifeMin = 1, lifeMax = 1;
    Shape shape = Shape::Point;
    Vector3f origin{0,0,0}, extent{1,1,1}, direction{0,0,1}, acceleration{0,0,0};
    float radius = 0, cone = 0, speedMin = 0, speedMax = 0, drag = 0;
    float orbit = 0, wobble = 0, frequency = 1;
    bool atTrigger = false;
    Mode mode = Mode::Billboard;
    bool additive = true;
    int order = 0;
    Vector3f normal{0,0,1};
    Vector4f color{1,1,1,1}, endColor{1,1,1,1}; // Linear.
    float intensity = 1, aspect = 1, stretch = 0;
    float angleMin = 0, angleMax = 0, spin = 0;
    // Empty mask = builtin soft disc. Otherwise graph or recipe or file, optional
    // node, channel (r/g/b/a/rgba), seed and resolution. File is package-relative.
    nlohmann::json mask = nlohmann::json::object();
    unsigned columns = 1, rows = 1;
    float scrollX = 0, scrollY = 0;
    Curve diameter, opacity, brightness, dissolve;
};

struct ParticleEffectAsset
{
    nlohmann::json definition;
    std::vector<EffectLayer> layers;
    double period = 0; // 0 = one shot. Each layer restarts every period otherwise.
    // Conservative for the entire effect: the sum of independent layer peaks.
    unsigned peakCandidates = 0;
    std::uint64_t revision = 1;
};

// A batch of births within one cycle. Ordinals are relative to the cycle.
// The optional burst and the rate stream both begin at start. Regular
// ordinals follow burst ordinals; each cycle has a half-open emit window.
// age = firstAge - threadIndex * interval.
struct EffectBirthRange
{
    unsigned cycle, first, count;
    float firstAge, interval;
};

bool CompileParticleEffect(const nlohmann::json& definition, ParticleEffectAsset& out, std::string& error);
nlohmann::json ParticleEffectSchema();
std::vector<EffectBirthRange> EffectBirths(const EffectLayer& layer, double period, double time, double stop = -1);
} // namespace Aurora
