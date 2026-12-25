#pragma once
#include "TextureGraph.h"
#include <cstdint>

namespace Aurora::TextureGen
{
// Must match texture-ops.hlsli.
enum class Op : uint32_t
{
    Input,
    Noise,
    FBM,
    Voronoi,
    Gradient,
    Stripes,
    Tile,
    Shape,
    Scatter,
    Warp,
    Transform,
    Levels,
    GradientMap,
    Invert,
    Blend,
    Channel,
    NormalFromHeight
};
struct Params
{
    uint32_t width = 0, height = 0;
    Op op = Op::Input;
    uint32_t seed = 0, tileable = 0, stops = 0, mode = 0, hasMask = 0;
    float p[4]{};
    float colors[4][4]{};
};
static_assert(sizeof(Params) == 112);
struct Step
{
    Params params;
    std::string name, slot;
    std::vector<size_t> sources;
    size_t lastRead = 0;
    bool scalar = false;
};
struct Plan
{
    std::vector<Step> steps;
    std::string key;
};
} // namespace Aurora::TextureGen
namespace Aurora
{
struct TextureGraph::Data
{
    struct Description;
    std::shared_ptr<Description> description;
    mutable std::shared_ptr<const TextureGen::Plan> plans[2];
    const TextureGen::Plan& Compile(bool tileable) const;
};
} // namespace Aurora
