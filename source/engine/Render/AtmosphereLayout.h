#pragma once

#include <cmath>

namespace Aurora
{
struct AtmosphereLayout
{
    unsigned edge, levels, slices, width, height;
    explicit constexpr AtmosphereLayout(bool low = false)
        : edge(low ? 32u : 64u), levels(low ? 6u : 7u), slices(low ? 16u : 32u),
          width(low ? 96u : 192u), height(low ? 54u : 108u) {}

    // Matched by physical-environment.hlsli. Row zero contains the SH and
    // solar transmittance table. Every face has a one-texel filter border.
    constexpr unsigned AtlasWidth() const { return 6*(edge+2); }
    constexpr unsigned AtlasHeight() const { return 2*(edge+levels); }
    constexpr unsigned MipY(unsigned mip) const { return 1+2*(edge-(edge>>mip))+2*mip; }
    constexpr unsigned FilterTexels() const
    {
        unsigned count = 0;
        for (unsigned n=edge; n; n>>=1) count += 6*(n+2)*(n+2);
        return count;
    }
    constexpr unsigned TileWidth() const { return slices+2; }
    constexpr unsigned TileHeight() const { return slices*9/16+2; }
    constexpr unsigned AerialWidth() const { return TileWidth()*8; }
    constexpr unsigned AerialHeight() const { return TileHeight()*(slices/8)*2; }
    static float FarCorner(float farPlane, float tanX, float tanY)
    {
        return farPlane*std::sqrt(1.0f+tanX*tanX+tanY*tanY);
    }
};
} // namespace Aurora
