#include "Render/MeshGen/SdfNoise.h"
#include "Core/DeterministicRandom.h"

#include <algorithm>
#include <cmath>

namespace Aurora::MeshGen
{
namespace
{

inline float Quintic(float t)
{
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

inline int WrapCell(int c, int period)
{
    if (period <= 0)
        return c;
    int m = c % period;
    return m < 0 ? m + period : m;
}

inline float HashTo01(std::uint64_t h)
{
    return static_cast<float>((h >> 40) & 0xFFFFFFu) * (1.0f / 16777216.0f);
}

inline float Hash2D(int ix, int iy, std::uint64_t seed, int px, int py)
{
    const std::uint64_t x = static_cast<std::uint64_t>(static_cast<std::uint32_t>(WrapCell(ix, px)));
    const std::uint64_t y = static_cast<std::uint64_t>(static_cast<std::uint32_t>(WrapCell(iy, py)));
    return HashTo01(SplitMix64(x * 0x9E3779B97F4A7C15ull ^ y * 0xBF58476D1CE4E5B9ull ^ seed));
}

inline float Hash3D(int ix, int iy, int iz, std::uint64_t seed)
{
    const std::uint64_t x = static_cast<std::uint64_t>(static_cast<std::uint32_t>(ix));
    const std::uint64_t y = static_cast<std::uint64_t>(static_cast<std::uint32_t>(iy));
    const std::uint64_t z = static_cast<std::uint64_t>(static_cast<std::uint32_t>(iz));
    return HashTo01(SplitMix64(x * 0x9E3779B97F4A7C15ull ^ y * 0xBF58476D1CE4E5B9ull ^
        z * 0x94D049BB133111EBull ^ seed));
}

inline float Lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

} // namespace

float ValueNoise2D(const Vector2f& p, std::uint64_t seed, int periodX, int periodY)
{
    const float fx = std::floor(p.x);
    const float fy = std::floor(p.y);
    const int ix = static_cast<int>(fx);
    const int iy = static_cast<int>(fy);
    const float u = Quintic(p.x - fx);
    const float v = Quintic(p.y - fy);

    const float v00 = Hash2D(ix, iy, seed, periodX, periodY);
    const float v10 = Hash2D(ix + 1, iy, seed, periodX, periodY);
    const float v01 = Hash2D(ix, iy + 1, seed, periodX, periodY);
    const float v11 = Hash2D(ix + 1, iy + 1, seed, periodX, periodY);
    return Lerp(Lerp(v00, v10, u), Lerp(v01, v11, u), v);
}

float ValueNoise3D(const Vector3f& p, std::uint64_t seed)
{
    const float fx = std::floor(p.x);
    const float fy = std::floor(p.y);
    const float fz = std::floor(p.z);
    const int ix = static_cast<int>(fx);
    const int iy = static_cast<int>(fy);
    const int iz = static_cast<int>(fz);
    const float u = Quintic(p.x - fx);
    const float v = Quintic(p.y - fy);
    const float w = Quintic(p.z - fz);

    const float c000 = Hash3D(ix, iy, iz, seed);
    const float c100 = Hash3D(ix + 1, iy, iz, seed);
    const float c010 = Hash3D(ix, iy + 1, iz, seed);
    const float c110 = Hash3D(ix + 1, iy + 1, iz, seed);
    const float c001 = Hash3D(ix, iy, iz + 1, seed);
    const float c101 = Hash3D(ix + 1, iy, iz + 1, seed);
    const float c011 = Hash3D(ix, iy + 1, iz + 1, seed);
    const float c111 = Hash3D(ix + 1, iy + 1, iz + 1, seed);

    const float x00 = Lerp(c000, c100, u);
    const float x10 = Lerp(c010, c110, u);
    const float x01 = Lerp(c001, c101, u);
    const float x11 = Lerp(c011, c111, u);
    return Lerp(Lerp(x00, x10, v), Lerp(x01, x11, v), w);
}

float Fbm2D(const Vector2f& p, int octaves, float lacunarity, float gain, std::uint64_t seed, int period)
{
    const int count = std::clamp(octaves, 1, 10);
    float sum = 0.0f;
    float total = 0.0f;
    float amp = 1.0f;
    float freq = 1.0f;
    int curPeriod = period;
    for (int i = 0; i < count; ++i)
    {
        sum += amp * ValueNoise2D(p * freq, HashSeed64(seed, static_cast<std::uint64_t>(i + 1)), curPeriod, curPeriod);
        total += amp;
        amp *= gain;
        freq *= lacunarity;
        if (curPeriod > 0)
            curPeriod = (std::max)(1, static_cast<int>(std::lround(curPeriod * lacunarity)));
    }
    return total > 0.0f ? (sum / total) : 0.0f;
}

float Fbm3D(const Vector3f& p, int octaves, float lacunarity, float gain, std::uint64_t seed)
{
    const int count = std::clamp(octaves, 1, 10);
    float sum = 0.0f;
    float total = 0.0f;
    float amp = 1.0f;
    float freq = 1.0f;
    for (int i = 0; i < count; ++i)
    {
        sum += amp * ValueNoise3D(p * freq, HashSeed64(seed, static_cast<std::uint64_t>(i + 101)));
        total += amp;
        amp *= gain;
        freq *= lacunarity;
    }
    return total > 0.0f ? (sum / total) : 0.0f;
}

float Ridged2D(const Vector2f& p, int octaves, float lacunarity, float gain, std::uint64_t seed, int period)
{
    const int count = std::clamp(octaves, 1, 10);
    float sum = 0.0f;
    float total = 0.0f;
    float amp = 1.0f;
    float freq = 1.0f;
    int curPeriod = period;
    for (int i = 0; i < count; ++i)
    {
        const float n = ValueNoise2D(p * freq, HashSeed64(seed, static_cast<std::uint64_t>(i + 201)), curPeriod, curPeriod);
        float ridge = 1.0f - std::fabs(n * 2.0f - 1.0f);
        ridge *= ridge;
        sum += amp * ridge;
        total += amp;
        amp *= gain;
        freq *= lacunarity;
        if (curPeriod > 0)
            curPeriod = (std::max)(1, static_cast<int>(std::lround(curPeriod * lacunarity)));
    }
    return total > 0.0f ? (sum / total) : 0.0f;
}

float Ridged3D(const Vector3f& p, int octaves, float lacunarity, float gain, std::uint64_t seed)
{
    const int count = std::clamp(octaves, 1, 10);
    float sum = 0.0f;
    float total = 0.0f;
    float amp = 1.0f;
    float freq = 1.0f;
    for (int i = 0; i < count; ++i)
    {
        const float n = ValueNoise3D(p * freq, HashSeed64(seed, static_cast<std::uint64_t>(i + 301)));
        float ridge = 1.0f - std::fabs(n * 2.0f - 1.0f);
        ridge *= ridge;
        sum += amp * ridge;
        total += amp;
        amp *= gain;
        freq *= lacunarity;
    }
    return total > 0.0f ? (sum / total) : 0.0f;
}

float Voronoi2D(const Vector2f& p, float jitter, bool edges, std::uint64_t seed, int period)
{
    const float j = std::clamp(jitter, 0.0f, 1.0f);
    const float fx = std::floor(p.x);
    const float fy = std::floor(p.y);
    const int cx = static_cast<int>(fx);
    const int cy = static_cast<int>(fy);
    const float lx = p.x - fx;
    const float ly = p.y - fy;

    float d1 = 1e9f;
    float d2 = 1e9f;
    const std::uint64_t s1 = HashSeed64(seed, 17u);
    const std::uint64_t s2 = HashSeed64(seed, 53u);
    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            const float jx = (Hash2D(cx + dx, cy + dy, s1, period, period) - 0.5f) * j;
            const float jy = (Hash2D(cx + dx, cy + dy, s2, period, period) - 0.5f) * j;
            const float rx = static_cast<float>(dx) + 0.5f + jx - lx;
            const float ry = static_cast<float>(dy) + 0.5f + jy - ly;
            const float distSq = rx * rx + ry * ry;
            if (distSq < d1)
            {
                d2 = d1;
                d1 = distSq;
            }
            else if (distSq < d2)
            {
                d2 = distSq;
            }
        }
    }
    const float f1 = std::sqrt((std::max)(0.0f, d1));
    if (!edges)
        return std::clamp(f1, 0.0f, 1.0f);
    const float f2 = std::sqrt((std::max)(0.0f, d2));
    return std::clamp(f2 - f1, 0.0f, 1.0f);
}

float Voronoi3D(const Vector3f& p, float jitter, bool edges, std::uint64_t seed)
{
    const float j = std::clamp(jitter, 0.0f, 1.0f);
    const float fx = std::floor(p.x);
    const float fy = std::floor(p.y);
    const float fz = std::floor(p.z);
    const int cx = static_cast<int>(fx);
    const int cy = static_cast<int>(fy);
    const int cz = static_cast<int>(fz);
    const float lx = p.x - fx;
    const float ly = p.y - fy;
    const float lz = p.z - fz;

    float d1 = 1e9f;
    float d2 = 1e9f;
    const std::uint64_t sx = HashSeed64(seed, 19u);
    const std::uint64_t sy = HashSeed64(seed, 47u);
    const std::uint64_t sz = HashSeed64(seed, 89u);
    for (int dz = -1; dz <= 1; ++dz)
    {
        for (int dy = -1; dy <= 1; ++dy)
        {
            for (int dx = -1; dx <= 1; ++dx)
            {
                const float jx = (Hash3D(cx + dx, cy + dy, cz + dz, sx) - 0.5f) * j;
                const float jy = (Hash3D(cx + dx, cy + dy, cz + dz, sy) - 0.5f) * j;
                const float jz = (Hash3D(cx + dx, cy + dy, cz + dz, sz) - 0.5f) * j;
                const float rx = static_cast<float>(dx) + 0.5f + jx - lx;
                const float ry = static_cast<float>(dy) + 0.5f + jy - ly;
                const float rz = static_cast<float>(dz) + 0.5f + jz - lz;
                const float distSq = rx * rx + ry * ry + rz * rz;
                if (distSq < d1)
                {
                    d2 = d1;
                    d1 = distSq;
                }
                else if (distSq < d2)
                {
                    d2 = distSq;
                }
            }
        }
    }
    const float f1 = std::sqrt((std::max)(0.0f, d1));
    if (!edges)
        return std::clamp(f1, 0.0f, 1.0f);
    const float f2 = std::sqrt((std::max)(0.0f, d2));
    return std::clamp(f2 - f1, 0.0f, 1.0f);
}

float Gyroid3D(const Vector3f& p, float frequency, float thickness)
{
    const float s = (std::max)(1e-4f, frequency);
    const Vector3f q = p * s;
    const float g = std::sin(q.x) * std::cos(q.y) +
        std::sin(q.y) * std::cos(q.z) +
        std::sin(q.z) * std::cos(q.x);
    return (std::fabs(g) / s) - thickness;
}

} // namespace Aurora::MeshGen
