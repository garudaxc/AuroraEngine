#include "Core/DeterministicRandom.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kInv24 = 1.0f / 16777216.0f; // 2^-24

} // namespace

std::uint64_t SplitMix64(std::uint64_t value) noexcept
{
    std::uint64_t z = value + 0x9e3779b97f4a7c15ull;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

std::uint64_t HashSeed64(std::uint64_t seed, std::uint64_t salt) noexcept
{
    return SplitMix64(seed ^ SplitMix64(salt + 0x517cc1b727220a95ull));
}

std::uint64_t HashString64(std::string_view text) noexcept
{
    // FNV-1a 64-bit followed by SplitMix64 avalanche.
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char ch : text)
    {
        hash ^= static_cast<std::uint64_t>(ch);
        hash *= 1099511628211ull;
    }
    return SplitMix64(hash);
}

DeterministicRng::DeterministicRng(std::uint64_t seed, std::uint64_t stream) noexcept
{
    Seed(seed, stream);
}

void DeterministicRng::Seed(std::uint64_t seed, std::uint64_t stream) noexcept
{
    rootSeed_ = seed;
    streamId_ = stream;
    hasSpareNormal_ = false;
    spareNormal_ = 0.0f;
    pcg32_srandom_r(&state_, seed, stream);
}

void DeterministicRng::Advance(std::uint64_t delta) noexcept
{
    hasSpareNormal_ = false;
    spareNormal_ = 0.0f;
    pcg32_advance_r(&state_, delta);
}

DeterministicRng DeterministicRng::Fork(std::uint64_t streamSalt) const noexcept
{
    const std::uint64_t childSeed = HashSeed64(rootSeed_, streamSalt);
    const std::uint64_t childStream = HashSeed64(streamId_, streamSalt ^ 0xa0761d6478bd642full);
    return DeterministicRng(childSeed, childStream);
}

DeterministicRng DeterministicRng::Fork(std::string_view domain) const noexcept
{
    return Fork(HashString64(domain));
}

std::uint32_t DeterministicRng::NextUInt32() noexcept
{
    return pcg32_random_r(&state_);
}

std::uint64_t DeterministicRng::NextUInt64() noexcept
{
    const std::uint64_t lo = static_cast<std::uint64_t>(NextUInt32());
    const std::uint64_t hi = static_cast<std::uint64_t>(NextUInt32());
    return (hi << 32) | lo;
}

std::uint32_t DeterministicRng::NextBounded(std::uint32_t bound) noexcept
{
    if (bound <= 1u)
        return 0u;
    return pcg32_boundedrand_r(&state_, bound);
}

std::int32_t DeterministicRng::RangeInt(std::int32_t minInclusive, std::int32_t maxInclusive) noexcept
{
    if (minInclusive > maxInclusive)
        std::swap(minInclusive, maxInclusive);
    const std::uint64_t span =
        static_cast<std::uint64_t>(static_cast<std::int64_t>(maxInclusive) - static_cast<std::int64_t>(minInclusive)) + 1ull;
    if (span == 0ull || span > 0x100000000ull)
        return static_cast<std::int32_t>(NextUInt32());
    if (span == 0x100000000ull)
        return static_cast<std::int32_t>(NextUInt32());
    const std::uint32_t offset = NextBounded(static_cast<std::uint32_t>(span));
    return static_cast<std::int32_t>(static_cast<std::int64_t>(minInclusive) + static_cast<std::int64_t>(offset));
}

float DeterministicRng::NextFloat01() noexcept
{
    return static_cast<float>(NextUInt32() >> 8u) * kInv24;
}

float DeterministicRng::RangeFloat(float minVal, float maxVal) noexcept
{
    if (minVal > maxVal)
        std::swap(minVal, maxVal);
    if (minVal == maxVal)
        return minVal;
    return minVal + (maxVal - minVal) * NextFloat01();
}

bool DeterministicRng::Chance(float probability) noexcept
{
    if (probability <= 0.0f)
        return false;
    if (probability >= 1.0f)
        return true;
    return NextFloat01() < probability;
}

float DeterministicRng::NextNormal(float mean, float stddev) noexcept
{
    if (stddev <= 0.0f)
        return mean;
    if (hasSpareNormal_)
    {
        hasSpareNormal_ = false;
        return mean + spareNormal_ * stddev;
    }

    const float u1 = (std::max)(NextFloat01(), 1.0e-7f);
    const float u2 = NextFloat01();
    const float radius = std::sqrt(-2.0f * std::log(u1));
    const float theta = kTwoPi * u2;
    spareNormal_ = radius * std::sin(theta);
    hasSpareNormal_ = true;
    return mean + (radius * std::cos(theta)) * stddev;
}

Vector2f DeterministicRng::NextInUnitDisk() noexcept
{
    const float r = std::sqrt(NextFloat01());
    const float theta = kTwoPi * NextFloat01();
    return Vector2f(r * std::cos(theta), r * std::sin(theta));
}

Vector2f DeterministicRng::NextOnUnitCircle() noexcept
{
    const float theta = kTwoPi * NextFloat01();
    return Vector2f(std::cos(theta), std::sin(theta));
}

Vector3f DeterministicRng::NextOnUnitSphere() noexcept
{
    const float z = RangeFloat(-1.0f, 1.0f);
    const float phi = kTwoPi * NextFloat01();
    const float r = std::sqrt((std::max)(0.0f, 1.0f - z * z));
    return Vector3f(r * std::cos(phi), r * std::sin(phi), z);
}

Vector3f DeterministicRng::NextInUnitSphere() noexcept
{
    const float radius = std::cbrt(NextFloat01());
    return NextOnUnitSphere() * radius;
}

Vector3f DeterministicRng::RangeVec3(const Vector3f& minVal, const Vector3f& maxVal) noexcept
{
    return Vector3f(
        RangeFloat(minVal.x, maxVal.x),
        RangeFloat(minVal.y, maxVal.y),
        RangeFloat(minVal.z, maxVal.z));
}

} // namespace Aurora
