#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace Aurora::OceanSpectrum
{
inline constexpr double Gravity = 9.81;
inline constexpr double TwoPi = 6.2831853071795864769;
inline constexpr std::array<double,3> Lengths = {1536.0,211.0,29.0};

// Propagation angles are clockwise from +Y. Spread is the half-power
// angle of the directional distribution. Hs is spectral Hm0, in metres.
struct Train
{
    double hs, period, direction, spread, gamma;
    bool operator==(const Train& other) const;
};
struct Sea
{
    Train wind, swell;
    std::uint32_t seed;
    bool operator==(const Sea& other) const;
};
Sea Preset(int preset, std::uint32_t seed);

struct Mode
{
    float real, imag, omega, inverseRadius;
};
static_assert(sizeof(Mode) == 16, "The compute shader reads float4 records.");

struct Band
{
    std::vector<Mode> modes;
    double variance = 0;
    double slopeVariance = 0;
    double meanK = 0;
};
struct Spectrum
{
    std::array<Band,3> bands;
    unsigned side = 0, count = 0;
    double variance = 0;
    double slopeVariance = 0;
};
double PowerWindow(unsigned index, unsigned count, unsigned side, double k);
Spectrum Build(const Sea& sea, bool performance);
void AdvanceEpoch(Spectrum& spectrum, double elapsed);
} // namespace Aurora::OceanSpectrum
