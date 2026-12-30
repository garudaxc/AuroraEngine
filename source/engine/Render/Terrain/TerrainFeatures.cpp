#include "Core/stdheader.h"
#include "Render/Terrain/TerrainFeatures.h"
#include "Render/MeshGen/SdfNoise.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <queue>

namespace Aurora
{
namespace
{
using V = Vector2f;
using Clock = std::chrono::steady_clock;
using Mask = std::vector<uint8_t>;
constexpr float kDeg = 0.01745329252f;
float Sat(float x) { return std::clamp(x, 0.f, 1.f); }
float Mix(float a, float b, float t) { return a + (b - a) * t; }
float Fade(float t) { t = Sat(t); return t * t * (3.f - 2.f * t); }
uint8_t Byte(float v) { return static_cast<uint8_t>(Sat(v) * 255.f + .5f); }
void SetLayer(uint8_t& layers, int shift, int value)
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
std::vector<V> Curve(const std::vector<V>& points, float spacing)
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

float Random01(std::uint64_t seed, int index)
{
    return MeshGen::ValueNoise2D(V(float(index), 17.f), seed);
}

bool Mountains(Grid& g, const TerrainFeature& f, std::uint64_t seed)
{
    auto controls = f.pointsXY;
    const V span = g.field.worldSizeXY;
    if (f.mode == "auto")
    {
        const bool vertical = Random01(seed, 0) > .5f;
        const float center = .22f + .56f * Random01(seed, 1);
        for (int i = 0; i < 8; ++i)
        {
            float along = .08f + .12f * i, across = center + .22f * (Random01(seed, 2 + i) - .5f);
            controls.push_back(g.lo + V(span.x * (vertical ? across : along), span.y * (vertical ? along : across)));
        }
    }
    auto spine = Curve(controls, (std::max)(g.step * 3.f, f.width * .06f));
    if (spine.size() < 2) return g.Fail("mountain_range needs a non-degenerate spine.");
    auto& body = g.Channel("mountain");
    auto& ridge = g.Channel("ridge");
    std::vector<float> uplift(g.h.size(), 0.f);
    auto stamp = [&](const std::vector<V>& line, float scale, bool branch) {
        const float radius = .5f * f.width * scale;
        return Raster(g, line, radius, [&](uint32 i, V p, const Hit& hit) {
            float t = (float(hit.segment) + hit.t) / float(line.size() - 1);
            float taper = branch ? 1.f - .85f * Fade(t) : .65f + .35f * Fade(5.f * (std::min)(t, 1.f - t));
            float distance = hit.distance / radius;
            float rough = MeshGen::Ridged2D(p * (4.f / f.width), 4, 2.1f, .53f, seed);
            float cross = Sat(1.f - distance * (1.15f - .32f * rough));
            float profile = std::pow(cross, hit.side > 0.f ? f.leftSlope : f.rightSlope) * Fade((1.f - distance) * 5.f);
            float influence = taper * profile * scale;
            float peak = MeshGen::Fbm2D(p * (1.9f / f.width), 3, 2.f, .54f, seed + 101);
            float height = f.height * influence * (.43f + .68f * peak + .29f * rough);
            uplift[i] = (std::max)(uplift[i], height);
            if (Byte(influence) > body[i])
            {
                body[i] = Byte(influence);
                SetLayer(g.field.featureLayers[i], 0, f.layer);
            }
            ridge[i] = (std::max)(ridge[i], Byte(taper * Fade(1.f - 4.f * distance)));
        });
    };
    if (!stamp(spine, 1.f, false)) return false;
    for (int j = 0; j < f.branches; ++j)
    {
        float t = (j + .2f + .6f * Random01(seed, 10 + j)) / f.branches;
        size_t k = (std::min)(size_t(t * (spine.size() - 1)), spine.size() - 2);
        V a = spine[k], dir = spine[k + 1] - a;
        dir.Normalize();
        const V side = V(-dir.y, dir.x) * (j % 2 ? 1.f : -1.f);
        float extent = f.width * (.48f + .52f * Random01(seed, 100 + j));
        V end = a + (side + dir * (Random01(seed, 200 + j) - .5f)) * extent;
        V mid = (a + end) * .5f + dir * ((Random01(seed, 300 + j) - .5f) * extent * .5f);
        if (!stamp(Curve({a, mid, end}, (std::max)(g.step * 2.f, f.width * .04f)), .58f, true)) return false;
    }
    for (size_t i = 0; i < g.h.size(); ++i)
        g.h[i] = (std::min)(g.field.maxHeight, g.h[i] + uplift[i]);
    return true;
}

// Assign a centre and a clearance to each search site. Search states include
// arrival heading so two approaches to a tight bend can have different costs.
bool RouteRoad(Grid& g, const TerrainFeature& f, std::uint64_t seed, std::vector<V>& controls)
{
    const V size = g.field.worldSizeXY;
    const float half = f.width * .5f + f.shoulder;
    const float spacing = (std::max)(g.step, f.width * .6f);
    const int nx = int(std::clamp(std::ceil(size.x / spacing), 8.f, 384.f));
    const int ny = int(std::clamp(std::ceil(size.y / spacing), 8.f, 384.f));
    const float sx = size.x / nx, sy = size.y / ny;
    auto pos = [&](int k) { return g.lo + V((k % nx + .5f) * sx, (k / nx + .5f) * sy); };
    auto site = [&](V p) {
        return std::clamp(int((p.y - g.lo.y) / sy), 0, ny - 1) * nx +
               std::clamp(int((p.x - g.lo.x) / sx), 0, nx - 1);
    };
    std::vector<float> height(nx * ny);
    std::vector<uint8_t> blocked(nx * ny);
    for (int k = 0; k < nx * ny; ++k) height[k] = g.At(pos(k)).Read(g.h.data());
    auto bed = g.field.masks.find("riverbed");
    if (bed != g.field.masks.end())
    {
        // Mark occupied sites once before dilating them by the road half width.
        std::vector<uint8_t> occupied(nx * ny);
        for (uint32 i = 0; i < g.h.size(); ++i)
            if (bed->second[i]) occupied[site(g.XY(i % g.n, i / g.n))] = 1;
        const int rx = (std::min)(nx, int(std::ceil(half / sx)) + 1);
        const int ry = (std::min)(ny, int(std::ceil(half / sy)) + 1);
        for (int j = 0; j < ny; ++j)
        {
            if (g.Cancelled()) return false;
            for (int i = 0; i < nx; ++i)
            {
                if (!occupied[j * nx + i]) continue;
                for (int y = (std::max)(0, j - ry); y <= (std::min)(ny - 1, j + ry); ++y)
                    std::fill(blocked.begin() + y * nx + (std::max)(0, i - rx),
                              blocked.begin() + y * nx + (std::min)(nx, i + rx + 1), uint8_t(1));
            }
        }
    }
    int start = 0, end = 0;
    if (f.hasStart)
    {
        if (!g.field.ContainsWorldXY(f.startXY.x, f.startXY.y) || !g.field.ContainsWorldXY(f.endXY.x, f.endXY.y))
            return g.Fail("Road endpoints must lie inside the terrain.");
        start = site(f.startXY);
        end = site(f.endXY);
        if (start == end && !blocked[start]) { controls = {f.startXY, f.endXY}; return true; }
    }
    else
    {
        // An automatically selected endpoint needs room for both shoulders.
        for (int k = 0; k < nx * ny; ++k)
        {
            const V p = pos(k) - g.lo;
            if ((std::min)({p.x, p.y, size.x - p.x, size.y - p.y}) < half) blocked[k] = 1;
        }
        // Sample connected pairs using a flood from a seeded open site.
        start = int(Random01(seed, 10) * nx * ny) % (nx * ny);
        for (int i = 0; i < nx * ny && blocked[start]; ++i) start = (start + 1) % (nx * ny);
        std::vector<int> queue{start};
        std::vector<bool> seen(nx * ny);
        seen[start] = true;
        float best = 0;
        end = start;
        for (size_t i = 0; i < queue.size(); ++i)
        {
            int k = queue[i];
            const float score = (pos(k) - pos(start)).Length() - 2.f * std::abs(height[k] - height[start]);
            if (score > best) { best = score; end = k; }
            for (int to : {k - nx, k + nx, k - 1, k + 1})
            {
                if (to < 0 || to >= nx * ny || std::abs(to % nx - k % nx) > 1 || seen[to] || blocked[to]) continue;
                queue.push_back(to);
                seen[to] = true;
            }
        }
    }
    if (blocked[start] || blocked[end] || start == end)
        return g.Fail("No road endpoint with enough clearance from the river.");
    constexpr int dx[] = {1,1,0,-1,-1,-1,0,1}, dy[] = {0,1,1,1,0,-1,-1,-1};
    using Entry = std::pair<float,int>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;
    std::vector<float> cost(nx * ny * 8, (std::numeric_limits<float>::max)());
    std::vector<int> prev(cost.size(), -1);
    for (int d = 0; d < 8; ++d)
    {
        cost[start * 8 + d] = 0.f;
        open.emplace(0.f, start * 8 + d);
    }
    const float grade = (std::max)(.02f, std::tan(f.maxSlopeDeg * kDeg));
    int last = -1;
    while (!open.empty())
    {
        if (g.Cancelled()) return false;
        auto [estimate, state] = open.top();
        open.pop();
        const int k = state / 8;
        if (estimate > cost[state] + (pos(k) - pos(end)).Length()) continue;
        if (k == end) { last = state; break; }
        for (int d = 0; d < 8; ++d)
        {
            int x = k % nx + dx[d], y = k / nx + dy[d];
            if (x < 0 || y < 0 || x >= nx || y >= ny) continue;
            const int to = y * nx + x, next = to * 8 + d;
            if (blocked[to] || blocked[k + dx[d]] || blocked[k + dy[d] * nx]) continue;
            const float len = (pos(k) - pos(to)).Length();
            const float slope = std::abs(height[k] - height[to]) / (len * grade);
            const int bend = std::abs(state % 8 - d);
            const float turn = float((std::min)(bend, 8 - bend));
            const float c = cost[state] + len * (1.f + .75f * slope * slope + .55f * turn * turn);
            if (c >= cost[next]) continue;
            cost[next] = c;
            prev[next] = state;
            open.emplace(c + (pos(to) - pos(end)).Length(), next);
        }
    }
    if (last < 0) return g.Fail("Road endpoints are separated by a river. Choose a route on one bank.");
    for (int s = last; s >= 0; s = prev[s])
        if (s == last || prev[s] < 0 || s % 8 != prev[s] % 8) controls.push_back(pos(s / 8));
    std::reverse(controls.begin(), controls.end());
    if (f.hasStart) { controls.front() = f.startXY; controls.back() = f.endXY; }
    return true;
}

// Low-pass a centreline in metres, then constrain its longitudinal profile.
// A tributary ending on an existing river inherits that river's surface level.
bool Carve(Grid& g, const TerrainFeature& f, const TerrainPath& path)
{
    const bool river = f.type == "river";
    const float width = f.width * path.scale, half = width * .5f;
    const float depth = river ? f.depth * path.scale : 0.f;
    auto line = Curve(path.pointsXY, (std::max)(g.step, width * .3f));
    if (line.size() < 2) return g.Fail("Terrain path must have 2..65536 distinct samples.");
    if (f.mode == "auto")
    {
        // A spline can bulge past the boundary even when every search node
        // is inside. Preserve explicit edge endpoints and river outlets.
        float margin = river || f.hasStart ? 0.f : half + f.shoulder;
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
    if (depth >= g.field.maxHeight - g.field.minHeight)
        return g.Fail("River depth exceeds the height range.");
    std::vector<float> z(line.size()), arc(line.size());
    for (size_t i = 0; i < line.size(); ++i)
    {
        z[i] = g.At(line[i]).Read(g.h.data());
        if (i) arc[i] = arc[i-1] + (line[i] - line[i-1]).Length();
    }
    const float smooth = (std::max)(width, g.step * 2.f);
    for (size_t i = 1; i < line.size(); ++i)
        z[i] = Mix(z[i], z[i-1], std::exp(-(arc[i] - arc[i-1]) / smooth));
    for (size_t i = line.size() - 1; i > 0; --i)
        z[i-1] = Mix(z[i-1], z[i], std::exp(-(arc[i] - arc[i-1]) / smooth));
    if (river)
    {
        for (size_t i = 0; i < z.size(); ++i)
        {
            z[i] = std::clamp(z[i] - depth * .3f, g.field.minHeight + depth, g.field.maxHeight);
            if (i) z[i] = (std::min)(z[i], z[i-1]);
        }
        float closest = (std::max)(half, g.step);
        for (const auto& profile : g.field.paths)
        {
            if (profile.type != "river") continue;
            for (const auto& p : profile.points)
            {
                float dist = (V(p.x, p.y) - line.back()).Length();
                if (dist >= closest) continue;
                closest = dist;
                z.back() = p.z - g.field.worldOriginZ;
            }
        }
        for (size_t i = z.size()-1; i > 0; --i) z[i-1] = (std::max)(z[i-1], z[i]);
    }
    else
    {
        const float slope = std::tan(f.maxSlopeDeg * kDeg);
        for (size_t i = 1; i < z.size(); ++i)
        {
            float limit = slope * (arc[i] - arc[i-1]);
            z[i] = std::clamp(z[i], z[i-1] - limit, z[i-1] + limit);
        }
    }
    TerrainProfile profile{f.type, path.featureIndex, {}, width, depth};
    for (size_t i = 0; i < line.size(); ++i)
        profile.points.emplace_back(line[i].x, line[i].y, z[i] + g.field.worldOriginZ);
    const auto scales = river && f.mode == "auto" ? RiverSectionScales(g.field, profile) : std::vector<float>{};
    g.field.paths.push_back(std::move(profile));

    auto& core = g.Channel(river ? "riverbed" : "road");
    auto& edge = g.Channel(river ? "riverbank" : "road_shoulder");
    auto& exclusion = g.Channel("vegetation_exclusion");
    const auto water = g.field.masks.find("riverbed");
    const float shoulder = river ? 0.f : f.shoulder;
    const float falloff = (std::max)(.01f, f.falloff);
    const float feather = (std::min)(half, (std::max)(g.step, width * .11f));
    bool crossed = false;
    if (!Raster(g, line, half + shoulder + falloff, [&](uint32 i, V, const Hit& hit) {
        const float scale = scales.empty() ? 1.f : Mix(scales[hit.segment], scales[hit.segment+1], hit.t);
        const float dist = hit.distance / scale;
        if (!river && water != g.field.masks.end() && water->second[i])
        {
            if (dist <= half + shoulder) crossed = true;
            return;
        }
        float weight = 1.f - Fade((dist - half - shoulder) / falloff);
        float center = 1.f - Fade((dist - half + feather) / feather);
        float grade = Mix(z[hit.segment], z[hit.segment + 1], hit.t);
        float target = grade;
        if (river)
        {
            // Broad gravel bed and rounded banks. Never fill an existing channel
            // at a junction, even when its feeder has a shallower cross section.
            target += depth * scale * (1.15f * Fade((dist / half - .3f) / .8f) - 1.f);
            if (core[i] || edge[i]) target = (std::min)(g.h[i], target);
        }
        g.h[i] = Mix(g.h[i], target, weight);
        float border = (1.f - center) * weight;
        if (Byte(center) > core[i])
        {
            core[i] = Byte(center);
            SetLayer(g.field.featureLayers[i], river ? 2 : 6, river ? f.bedLayer : f.layer);
        }
        if (Byte(border) > edge[i])
        {
            edge[i] = Byte(border);
            SetLayer(g.field.featureLayers[i], river ? 4 : 6, river ? f.bankLayer : f.layer);
        }
        exclusion[i] = (std::max)(exclusion[i], Byte(1.f - Fade((dist - half - shoulder) / (.5f * falloff))));
    })) return false;
    return !crossed || g.Fail("Road crosses a riverbed. Move the road or use automatic routing.");
}

} // namespace

std::vector<float> RiverSectionScales(const TerrainCpuField& field, const TerrainProfile& profile)
{
    // D8 can run beside the fitted spline. Search a narrow neighbourhood and
    // accumulate the maximum log catchment to avoid pinching the river at bends.
    const float dx = field.CellSizeX(), dy = field.CellSizeY();
    std::vector<float> scales;
    float catchment = 0.f;
    for (const auto& p : profile.points)
    {
        for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            catchment = (std::max)(catchment, field.SampleMask("flow", p.x + dx*x, p.y + dy*y));
        scales.push_back(catchment);
    }
    if (scales.empty()) return scales;
    const float peak = (std::max)(.01f, scales.back());
    const float floor = std::clamp(3.f * (std::max)(dx, dy) / profile.width, .48f, 1.f);
    for (auto& s : scales) s = Mix(floor, 1.f, (s / peak) * (s / peak));
    for (size_t i = scales.size() - 1; i > 0; --i)
        scales[i-1] = Mix(scales[i-1], scales[i], .55f);
    return scales;
}

float TerrainCpuField::SampleMask(const std::string& name, float x, float y) const
{
    auto it = masks.find(name);
    if (it == masks.end() || resolution < 2 || !ContainsWorldXY(x, y)) return 0.f;
    const V lo = WorldMinXY();
    return Location(resolution, (x - lo.x) / CellSizeX(), (y - lo.y) / CellSizeY()).Read(it->second.data()) / 255.f;
}

bool ApplyTerrainFeatures(const TerrainRecipe& recipe, TerrainCpuField& field, std::vector<float>& h,
    std::atomic<bool>* cancelFlag, std::string& error)
{
    Grid g{field, h, cancelFlag, error};
    for (float& z : h)
    {
        if (!std::isfinite(z)) return g.Fail("Landform base contains a non-finite height.");
        z = std::clamp(z, field.minHeight, field.maxHeight);
    }
    auto start = Clock::now();
    auto record = [&](const char* key) {
        auto end = Clock::now();
        field.timingsMs[key] = std::chrono::duration<double, std::milli>(end - start).count();
        start = end;
    };
    field.featureLayers.resize(h.size());
    auto seed = [&](size_t i) {
        return recipe.seed ^ (0x9e3779b97f4a7c15ULL * (i+1)) ^ recipe.features[i].seedOffset;
    };
    for (size_t i = 0; i < recipe.features.size(); ++i)
    {
        const auto& f = recipe.features[i];
        if (f.type == "mountain_range" && !Mountains(g, f, seed(i))) return false;
    }
    record("mountains");
    std::vector<TerrainPath> rivers;
    if (!ApplyTerrainHydrology(recipe, field, h, rivers, cancelFlag, error)) return false;
    record("hydrology");
    for (size_t i = 0; i < recipe.features.size(); ++i)
    {
        const auto& f = recipe.features[i];
        if (f.type == "river" && f.mode == "manual") rivers.push_back({i, f.pointsXY, 1.f});
    }
    for (const auto& river : rivers)
        if (!Carve(g, recipe.features[river.featureIndex], river)) return false;
    record("rivers");
    for (size_t i = 0; i < recipe.features.size(); ++i)
    {
        const auto& f = recipe.features[i];
        if (f.type != "road") continue;
        TerrainPath road{i, f.pointsXY, 1.f};
        if (f.mode == "auto" && !RouteRoad(g, f, seed(i), road.pointsXY)) return false;
        if (!Carve(g, f, road)) return false;
    }
    record("roads");
    return !g.Cancelled();
}

bool PaintTerrainFeatures(const TerrainRecipe& recipe, const TerrainCpuField& field, uint32 res,
    std::vector<uint8_t>& weights, std::atomic<bool>* cancelFlag, std::string& error)
{
    if (field.featureLayers.size() != field.heightMeters.size())
    {
        error = "Feature painting requires the matching generated terrain field.";
        return false;
    }
    auto channel = [&](const char* key) -> const uint8_t* {
        auto it = field.masks.find(key);
        return it == field.masks.end() ? nullptr : it->second.data();
    };
    const auto mountain = channel("mountain"), ridge = channel("ridge");
    const auto erosion = channel("erosion"), sediment = channel("deposition");
    const auto bed = channel("riverbed"), bank = channel("riverbank");
    const auto road = channel("road"), shoulder = channel("road_shoulder");
    const float step = float(field.resolution - 1) / float(res - 1);
    for (uint32 y = 0; y < res; ++y)
    {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
        {
            error = "Cancelled.";
            return false;
        }
        for (uint32 x = 0; x < res; ++x)
        {
            const Location p(field.resolution, x * step, y * step);
            auto mask = [&](const uint8_t* src) { return src ? p.Read(src) / 255.f : 0.f; };
            uint8_t* px = &weights[(size_t(y) * res + x) * 4];
            float w[] = {float(px[0]), float(px[1]), float(px[2]), float(px[3])};
            auto paint = [&](int layer, float amount) {
                if (amount <= 0.f) return;
                for (int j = 0; j < 4; ++j) w[j] = Mix(w[j], layer == j ? 255.f : 0.f, amount);
            };
            // Layer indices are categorical. Choose the most influential texel
            // of this particular mask instead of interpolating an integer id.
            auto layer = [&](const uint8_t* src, int shift) {
                size_t k = p.base;
                if (src && res != field.resolution)
                {
                    float best = -1.f;
                    for (int j = 0; j < 4; ++j)
                    {
                        const size_t index = p.base + ((j & 2) ? p.stride : 0) + (j & 1);
                        float strength = src[index] * ((j & 1) ? p.x : 1.f - p.x) * ((j & 2) ? p.y : 1.f - p.y);
                        if (strength > best) { best = strength; k = index; }
                    }
                }
                else k += (p.x > .5f ? 1 : 0) + (p.y > .5f ? p.stride : 0);
                return (field.featureLayers[k] >> shift) & 3;
            };
            if (mountain) paint(layer(mountain, 0), mask(mountain)*.27f + mask(ridge)*.55f);
            paint(recipe.erosion.rockLayer, mask(erosion)*.88f);
            // Thermal settling on a cliff should not paint a continuous stripe
            // of alluvium on a face that is still steep after relaxation.
            float deposit = mask(sediment);
            if (deposit > 0.f)
            {
                auto top = field.heightMeters.data() + p.base;
                auto bottom = top + p.stride;
                float dx = Mix(top[1] - top[0], bottom[1] - bottom[0], p.y) / field.CellSizeX();
                float dy = Mix(bottom[0] - top[0], bottom[1] - top[1], p.x) / field.CellSizeY();
                paint(recipe.erosion.sedimentLayer, deposit * .85f / (1.f + 2.f * (dx * dx + dy * dy)));
            }
            if (bank) paint(layer(bank, 4), mask(bank)*.94f);
            if (bed) paint(layer(bed, 2), mask(bed));
            if (shoulder) paint(layer(shoulder, 6), mask(shoulder)*.64f);
            if (road) paint(layer(road, 6), mask(road));
            int total = 0, largest = 0;
            for (int j = 0; j < 4; ++j)
            {
                px[j] = uint8_t(w[j] + .5f);
                total += px[j];
                if (px[j] > px[largest]) largest = j;
            }
            px[largest] = uint8_t(px[largest] + 255 - total);
        }
    }
    return true;
}
} // namespace Aurora
