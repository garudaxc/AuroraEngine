#pragma once

#include "Render/Terrain/TerrainFeatures.h"

#include <algorithm>
#include <cmath>

namespace Aurora::TerrainDetail
{
using V = Vector2f;
using Mask = std::vector<uint8_t>;
constexpr float kDeg = 0.01745329252f;
inline float Sat(float x) { return std::clamp(x, 0.f, 1.f); }
inline float Mix(float a, float b, float t) { return a + (b - a) * t; }
inline float Fade(float t) { t = Sat(t); return t * t * (3.f - 2.f * t); }
inline uint8_t Byte(float v) { return static_cast<uint8_t>(Sat(v) * 255.f + .5f); }
inline void SetLayer(uint8_t& layers, int shift, int value)
{
    layers = static_cast<uint8_t>((layers & ~(3 << shift)) | ((value & 3) << shift));
}

// Height, semantic masks and material painting use the same endpoint-aligned grid.
struct Location
{
    size_t base;
    uint32 stride;
    float x, y;
    Location(uint32 res, float gx, float gy) : stride(res)
    {
        gx = std::clamp(gx, 0.f, float(res - 1));
        gy = std::clamp(gy, 0.f, float(res - 1));
        const uint32 ix = (std::min)(uint32(gx), res - 2), iy = (std::min)(uint32(gy), res - 2);
        base = size_t(iy) * res + ix;
        x = gx - ix;
        y = gy - iy;
    }
    template<class T> float Read(const T* p) const
    {
        p += base;
        return Mix(Mix(float(p[0]), float(p[1]), x), Mix(float(p[stride]), float(p[stride + 1]), x), y);
    }
};

struct Grid
{
    TerrainCpuField& field;
    std::vector<float>& h;
    std::atomic<bool>* cancel;
    std::string& error;
    uint32 n = field.resolution;
    V lo = field.WorldMinXY();
    float dx = field.CellSizeX(), dy = field.CellSizeY();
    float step = (std::max)(dx, dy);
    V XY(uint32 x, uint32 y) const { return lo + V(x * dx, y * dy); }
    Location At(V p) const { return {n, (p.x - lo.x) / dx, (p.y - lo.y) / dy}; }
    bool Fail(const std::string& s) { error = s; return false; }
    bool Cancelled() const
    {
        if (!cancel || !cancel->load(std::memory_order_relaxed)) return false;
        error = "Cancelled.";
        return true;
    }
    Mask& Channel(const char* name)
    {
        auto& data = field.masks[name];
        data.resize(h.size());
        return data;
    }
};

// Interpolating Hermite spline. Tangent lengths are limited by the shorter
// neighbouring chord to keep closely spaced controls from overshooting a bend.
inline std::vector<V> Curve(const std::vector<V>& points, float spacing)
{
    std::vector<V> out;
    if (points.size() < 2) return out;
    out.push_back(points.front());
    auto tangent = [&](size_t i) {
        if (!i) return points[1] - points[0];
        if (i + 1 == points.size()) return points[i] - points[i - 1];
        V a = points[i] - points[i - 1], b = points[i + 1] - points[i];
        float la = (std::max)(1e-5f, a.Length()), lb = (std::max)(1e-5f, b.Length());
        return (a / la + b / lb) * (.5f * (std::min)(la, lb));
    };
    for (size_t i = 1; i < points.size(); ++i)
    {
        const V a = points[i - 1], b = points[i], u = tangent(i - 1), v = tangent(i);
        const int count = int(std::clamp(std::ceil((b - a).Length() / spacing), 1.f, 4096.f));
        if (out.size() + count > 65536) return {};
        for (int j = 1; j <= count; ++j)
        {
            float t = float(j) / count, s = 1.f - t;
            V p = a * (s*s*(1 + 2*t)) + b * (t*t*(1 + 2*s)) + (u*s - v*t) * (s*t);
            if ((p - out.back()).LengthSQ() > 1e-8f) out.push_back(p);
        }
    }
    return out;
}

inline std::uint64_t FeatureSeed(const TerrainRecipe& recipe, size_t index)
{
    return recipe.seed ^ (0x9e3779b97f4a7c15ULL * (index+1)) ^ recipe.features[index].seedOffset;
}

inline bool FitPath(Grid& g, const TerrainFeature& f, const TerrainPath& path, std::vector<V>& line)
{
    const float width = f.width * path.scale;
    line = Curve(path.pointsXY, (std::max)(g.step, width * .3f));
    if (line.size() < 2) return g.Fail("Terrain path must have 2..65536 distinct samples.");
    if (f.mode == "auto")
    {
        // A spline can bulge past the boundary even when every search node
        // is inside. Preserve explicit edge endpoints and river outlets.
        const float margin = f.type == "river" || f.hasStart ? 0.f : width * .5f + f.shoulder;
        V hi = g.field.WorldMaxXY();
        for (V& p : line)
        {
            p.x = std::clamp(p.x, g.lo.x + margin, hi.x - margin);
            p.y = std::clamp(p.y, g.lo.y + margin, hi.y - margin);
        }
        line.erase(std::unique(line.begin(), line.end(), [](V a, V b) {
            return (a - b).LengthSQ() <= 1e-8f;
        }), line.end());
        if (line.size() < 2) return g.Fail("Degenerate route on the terrain boundary.");
    }
    return true;
}

struct Hit
{
    size_t segment = 0;
    float t = 0, distance = 0, side = 0;
};

// Bin each segment into the tiles touched by its expanded AABB. Each vertex is
// visited at most once per path, including the inside of hairpin bends.
template<class F>
bool Raster(Grid& g, const std::vector<V>& line, float radius, F visit)
{
    constexpr uint32 tile = 16;
    const uint32 dim = (g.n + tile - 1) / tile;
    std::vector<std::vector<uint32>> bins(size_t(dim) * dim);
    auto bin = [=](float v) { return uint32(std::clamp(v / tile, 0.f, float(dim - 1))); };
    size_t references = 0;
    for (uint32 i = 0; i + 1 < line.size(); ++i)
    {
        if (g.Cancelled()) return false;
        const V a = line[i] - g.lo, b = line[i + 1] - g.lo;
        uint32 x0 = bin(((std::min)(a.x, b.x) - radius) / g.dx);
        uint32 y0 = bin(((std::min)(a.y, b.y) - radius) / g.dy);
        uint32 x1 = bin(((std::max)(a.x, b.x) + radius) / g.dx);
        uint32 y1 = bin(((std::max)(a.y, b.y) + radius) / g.dy);
        references += size_t(x1 - x0 + 1) * (y1 - y0 + 1);
        if (references > 8u * 1024 * 1024) return g.Fail("Terrain path is too dense for this width.");
        for (uint32 y = y0; y <= y1; ++y)
            for (uint32 x = x0; x <= x1; ++x) bins[y * dim + x].push_back(i);
    }
    for (uint32 by = 0; by < dim; ++by)
    {
        if (g.Cancelled()) return false;
        for (uint32 bx = 0; bx < dim; ++bx)
        {
            const auto& bucket = bins[by * dim + bx];
            if (bucket.empty()) continue;
            if (g.Cancelled()) return false;
            for (uint32 y = by * tile; y < (std::min)(g.n, (by + 1) * tile); ++y)
            for (uint32 x = bx * tile; x < (std::min)(g.n, (bx + 1) * tile); ++x)
            {
                const V p = g.XY(x, y);
                float best = radius * radius;
                Hit hit;
                for (uint32 i : bucket)
                {
                    const V d = line[i + 1] - line[i], delta = p - line[i];
                    float t = Sat(delta.Dot(d) / d.LengthSQ());
                    float dd = (delta - d * t).LengthSQ();
                    if (dd >= best) continue;
                    best = dd;
                    hit = {i, t, 0, d.x * delta.y - d.y * delta.x};
                }
                if (best >= radius * radius) continue;
                hit.distance = std::sqrt(best);
                visit(y * g.n + x, p, hit);
            }
        }
    }
    return true;
}

bool ShapeNaturalRivers(Grid& grid, const TerrainRecipe& recipe, const std::vector<TerrainPath>& paths, bool valleyPass);
bool RaiseRange(Grid& grid, const TerrainFeature& feature, const std::vector<V>& spine, std::uint64_t seed,
    std::vector<float>& uplift);
bool EvolveWatersheds(Grid& grid, const TerrainRecipe& recipe, const std::vector<TerrainPath>& rivers);
} // namespace Aurora::TerrainDetail
