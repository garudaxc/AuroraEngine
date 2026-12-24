#pragma once

#include "Math/Vector.h"
#include "pcg/pcg_basic.h"

#include <cstdint>
#include <string_view>

namespace Aurora
{

// SplitMix64 mixing utilities for deriving high-entropy, bit-exact 64-bit seeds
// across platforms and compilers.
std::uint64_t SplitMix64(std::uint64_t value) noexcept;
std::uint64_t HashSeed64(std::uint64_t seed, std::uint64_t salt) noexcept;
std::uint64_t HashString64(std::string_view text) noexcept;

// Cross-platform bit-exact deterministic PRNG built on Melissa O'Neill's PCG32.
// Avoids STL <random> distributions (whose implementations vary between MSVC,
// libstdc++, and libc++) so identical seeds produce identical results on
// Windows, Android, and HarmonyOS.
class DeterministicRng
{
public:
    static constexpr std::uint64_t kDefaultSeed = 0x853c49e6748fea9bull;
    static constexpr std::uint64_t kDefaultStream = 0xda3e39cb94b95bdbull;

    explicit DeterministicRng(std::uint64_t seed = kDefaultSeed,
        std::uint64_t stream = kDefaultStream) noexcept;

    void Seed(std::uint64_t seed, std::uint64_t stream = kDefaultStream) noexcept;
    void Advance(std::uint64_t delta) noexcept;

    // Derives an independent child RNG stream from this generator's root seed/stream
    // without consuming or mutating the current generator's state.
    DeterministicRng Fork(std::uint64_t streamSalt) const noexcept;
    DeterministicRng Fork(std::string_view domain) const noexcept;

    std::uint64_t RootSeed() const noexcept { return rootSeed_; }
    std::uint64_t StreamId() const noexcept { return streamId_; }

    std::uint32_t NextUInt32() noexcept;
    std::uint64_t NextUInt64() noexcept;
    std::uint32_t NextBounded(std::uint32_t bound) noexcept;
    std::int32_t RangeInt(std::int32_t minInclusive, std::int32_t maxInclusive) noexcept;

    // Exact 24-bit mantissa uniform float in [0.0f, 1.0f).
    float NextFloat01() noexcept;
    // Uniform float in [minVal, maxVal]. If minVal > maxVal, bounds are swapped.
    float RangeFloat(float minVal, float maxVal) noexcept;
    bool Chance(float probability) noexcept;

    // Deterministic Box-Muller normal sample with guard against log(0).
    float NextNormal(float mean = 0.0f, float stddev = 1.0f) noexcept;

    // Uniform area/perimeter/volume geometric samplers (Z-up right-handed convention).
    Vector2f NextInUnitDisk() noexcept;
    Vector2f NextOnUnitCircle() noexcept;
    Vector3f NextInUnitSphere() noexcept;
    Vector3f NextOnUnitSphere() noexcept;
    Vector3f RangeVec3(const Vector3f& minVal, const Vector3f& maxVal) noexcept;

private:
    pcg32_random_t state_{};
    std::uint64_t rootSeed_ = kDefaultSeed;
    std::uint64_t streamId_ = kDefaultStream;
    bool hasSpareNormal_ = false;
    float spareNormal_ = 0.0f;
};

} // namespace Aurora
