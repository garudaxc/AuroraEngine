#pragma once
#include "TextureGraph.h"
#include <cstdint>
#include <stdexcept>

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
    NormalFromHeight,
    Constant,
    Ramp
};
struct Params
{
    uint32_t width = 0, height = 0;
    Op op = Op::Input;
    uint32_t seed = 0, tileable = 0, stops = 0, mode = 0, hasMask = 0;
    float p[4]{};
    float colors[4][4]{};
    uint32_t offsetX = 0, offsetY = 0, reserved[2]{};
};
static_assert(sizeof(Params) == 128);
struct Step
{
    Params params;
    std::string name, slot;
    std::vector<size_t> sources;
    size_t lastRead = 0;
    bool scalar = false;
    bool unresolved = false;
};

// Re-run after rebinding an Input. Unresolved slots may be diagnosed without
// confusing their temporary type with a known vector or scalar.
template<class Fetch>
void ResolveType(Step& step,Fetch fetch,bool strict)
{
    auto checkScalar=[&](size_t index,const char* role) {
        const auto& src=fetch(step.sources.at(index));
        if (strict && !src.unresolved && !src.scalar)
            throw std::invalid_argument(std::string("expected scalar ")+role);
    };
    switch (step.params.op)
    {
    case Op::Warp: case Op::Transform: case Op::Levels: case Op::Invert:
    {
        const auto& src=fetch(step.sources.at(0));
        step.scalar=src.scalar;
        step.unresolved=src.unresolved;
        break;
    }
    case Op::NormalFromHeight: case Op::GradientMap: case Op::Ramp:
        checkScalar(0,"source");
        break;
    case Op::Blend:
    {
        const auto& a=fetch(step.sources.at(0));
        const auto& b=fetch(step.sources.at(1));
        step.scalar=a.scalar && b.scalar;
        step.unresolved=(a.unresolved || b.unresolved) && (a.scalar || a.unresolved) && (b.scalar || b.unresolved);
        if (step.params.hasMask) checkScalar(2,"mask");
        break;
    }
    default: break;
    }
}
struct Plan
{
    std::vector<Step> steps;
    std::string key;
    std::map<std::string, size_t> roots;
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
