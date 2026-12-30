#include "Core/stdheader.h"
#include "Render/Terrain/TerrainGenerator.h"
#include "Render/Terrain/TerrainFeatures.h"
#include "Render/MeshGen/SdfNoise.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <chrono>
#include <mutex>
#include <tuple>

namespace Aurora
{
namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kDegToRad = kPi / 180.0f;

float SmoothStep(float edge0, float edge1, float x)
{
    if (std::abs(edge1 - edge0) < 1e-6f)
        return x >= edge1 ? 1.0f : 0.0f;
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float RangeMask(float v, float lo, float hi, float falloff)
{
    const float f = (std::max)(0.001f, falloff);
    const float up = SmoothStep(lo - f, lo + f * 0.25f, v);
    const float down = 1.0f - SmoothStep(hi - f * 0.25f, hi + f, v);
    return std::clamp(up * down, 0.0f, 1.0f);
}

float DistPointToSegmentSq(const Vector2f& p, const Vector2f& a, const Vector2f& b, float& outT)
{
    const Vector2f ab = b - a;
    const float lenSq = ab.x * ab.x + ab.y * ab.y;
    if (lenSq < 1e-8f)
    {
        outT = 0.0f;
        const Vector2f d = p - a;
        return d.x * d.x + d.y * d.y;
    }
    outT = std::clamp(((p.x - a.x) * ab.x + (p.y - a.y) * ab.y) / lenSq, 0.0f, 1.0f);
    const Vector2f proj(a.x + ab.x * outT, a.y + ab.y * outT);
    const Vector2f d = p - proj;
    return d.x * d.x + d.y * d.y;
}

// Tileable value/gradient noise on [0, period) x [0, period) for seamless terrain textures & macro variation.
float HashPeriodic(int ix, int iy, int period, std::uint64_t seed)
{
    int wx = ix % period;
    int wy = iy % period;
    if (wx < 0) wx += period;
    if (wy < 0) wy += period;
    std::uint64_t h = seed ^ (static_cast<std::uint64_t>(wx) * 0x9e3779b97f4a7c15ull) ^
        (static_cast<std::uint64_t>(wy) * 0xbf58476d1ce4e5b9ull);
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ull;
    h ^= h >> 27;
    h *= 0x94d049bb133111ebull;
    h ^= h >> 31;
    return static_cast<float>(h & 0xFFFFFFu) / static_cast<float>(0x1000000u);
}

float TileableValueNoise(float u, float v, int period, std::uint64_t seed)
{
    const float x = u * static_cast<float>(period);
    const float y = v * static_cast<float>(period);
    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(x0);
    const float fy = y - static_cast<float>(y0);
    const float sx = fx * fx * (3.0f - 2.0f * fx);
    const float sy = fy * fy * (3.0f - 2.0f * fy);

    const float v00 = HashPeriodic(x0, y0, period, seed);
    const float v10 = HashPeriodic(x0 + 1, y0, period, seed);
    const float v01 = HashPeriodic(x0, y0 + 1, period, seed);
    const float v11 = HashPeriodic(x0 + 1, y0 + 1, period, seed);
    const float a = v00 + (v10 - v00) * sx;
    const float b = v01 + (v11 - v01) * sx;
    return a + (b - a) * sy;
}

float TileableFbm(float u, float v, int basePeriod, int octaves, std::uint64_t seed)
{
    float sum = 0.0f;
    float amp = 0.5f;
    float norm = 0.0f;
    int period = (std::max)(2, basePeriod);
    for (int i = 0; i < octaves; ++i)
    {
        sum += amp * TileableValueNoise(u, v, period, seed + static_cast<std::uint64_t>(i) * 1315423911ull);
        norm += amp;
        amp *= 0.5f;
        period *= 2;
    }
    return norm > 0.0f ? (sum / norm) : 0.5f;
}

float TileableVoronoi(float u, float v, int cells, std::uint64_t seed, float& outEdgeDist)
{
    const float x = u * static_cast<float>(cells);
    const float y = v * static_cast<float>(cells);
    const int cx = static_cast<int>(std::floor(x));
    const int cy = static_cast<int>(std::floor(y));
    float d1 = 1e9f;
    float d2 = 1e9f;
    for (int oy = -1; oy <= 1; ++oy)
    {
        for (int ox = -1; ox <= 1; ++ox)
        {
            const int nx = cx + ox;
            const int ny = cy + oy;
            const float jx = HashPeriodic(nx, ny, cells, seed ^ 0x12345678ull);
            const float jy = HashPeriodic(nx, ny, cells, seed ^ 0x87654321ull);
            const float px = static_cast<float>(nx) + jx;
            const float py = static_cast<float>(ny) + jy;
            const float dx = px - x;
            const float dy = py - y;
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist < d1)
            {
                d2 = d1;
                d1 = dist;
            }
            else if (dist < d2)
            {
                d2 = dist;
            }
        }
    }
    outEdgeDist = std::clamp(d2 - d1, 0.0f, 1.0f);
    return std::clamp(d1, 0.0f, 1.0f);
}

uint8_t FloatToSrgbByte(float lin)
{
    const float c = std::clamp(lin, 0.0f, 1.0f);
    const float s = c <= 0.0031308f ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
    return static_cast<uint8_t>(std::lround(std::clamp(s, 0.0f, 1.0f) * 255.0f));
}

uint8_t FloatToByte(float v)
{
    return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

void ApplyBlendValue(float& cur, float val, const std::string& blend, float weight)
{
    if (blend == "set")
        cur = val;
    else if (blend == "multiply")
        cur *= val;
    else if (blend == "max")
        cur = (std::max)(cur, val);
    else if (blend == "min")
        cur = (std::min)(cur, val);
    else if (blend == "mix")
        cur = cur + (val - cur) * weight;
    else
        cur += val; // add
}

void NormalizeSplat4(float w0, float w1, float w2, float w3, uint8_t out[4])
{
    w0 = (std::max)(0.0f, w0);
    w1 = (std::max)(0.0f, w1);
    w2 = (std::max)(0.0f, w2);
    w3 = (std::max)(0.0f, w3);
    const float sum = w0 + w1 + w2 + w3;
    if (sum <= 1e-6f)
    {
        out[0] = 255;
        out[1] = out[2] = out[3] = 0;
        return;
    }
    const float inv = 255.0f / sum;
    int q[4] = {
        static_cast<int>(std::lround(w0 * inv)),
        static_cast<int>(std::lround(w1 * inv)),
        static_cast<int>(std::lround(w2 * inv)),
        static_cast<int>(std::lround(w3 * inv)),
    };
    int dom = 0;
    for (int i = 1; i < 4; ++i)
    {
        if (q[i] > q[dom])
            dom = i;
    }
    const int total = q[0] + q[1] + q[2] + q[3];
    q[dom] = std::clamp(q[dom] + (255 - total), 0, 255);
    for (int i = 0; i < 4; ++i)
        out[i] = static_cast<uint8_t>(std::clamp(q[i], 0, 255));
}

uint32 FindTerrainCell(float p, float origin, float step, uint32 last, float& fraction)
{
    // Jolt stores float vertices. On a steep cell, taking just the fractional
    // part of the grid index amplifies world-coordinate rounding into height error.
    const float grid = step > 0.0f ? std::clamp((p - origin) / step, 0.0f, static_cast<float>(last)) : 0.0f;
    uint32 cell = (std::min)(static_cast<uint32>(grid), last - 1u);
    float a = origin + step * static_cast<float>(cell);
    float b = origin + step * static_cast<float>(cell + 1u);
    if (p < a && cell > 0)
    {
        b = a;
        --cell;
        a = origin + step * static_cast<float>(cell);
    }
    else if (p > b && cell + 1u < last)
    {
        a = b;
        ++cell;
        b = origin + step * static_cast<float>(cell + 1u);
    }
    fraction = b > a ? std::clamp((p - a) / (b - a), 0.0f, 1.0f) : 0.0f;
    return cell;
}

} // namespace

// ============================================================================
// TerrainCpuField Sampling
// ============================================================================

bool TerrainCpuField::ContainsWorldXY(float worldX, float worldY) const
{
    const Vector2f lo = WorldMinXY();
    const Vector2f hi = WorldMaxXY();
    return worldX >= lo.x && worldX <= hi.x && worldY >= lo.y && worldY <= hi.y;
}

float TerrainCpuField::SampleHeight(float worldX, float worldY) const
{
    if (!IsValid())
        return worldOriginZ;

    // Jolt's grid starts at (minX, maxY) because Aurora Y maps to -Z. Its two
    // triangles share the (0,0)-(1,1) diagonal in that reversed grid.
    const uint32 last = resolution - 1u;
    float fx, fy;
    const uint32 x0 = FindTerrainCell(worldX, WorldMinXY().x, CellSizeX(), last, fx);
    const uint32 y0 = FindTerrainCell(-worldY, -WorldMaxXY().y, CellSizeY(), last, fy);
    const float* top = heightMeters.data() + static_cast<size_t>(last - y0) * resolution + x0;
    const float* bottom = top - resolution;
    if (fy >= fx)
        return top[0] + fy * (bottom[0] - top[0]) + fx * (bottom[1] - bottom[0]);
    return top[0] + fx * (top[1] - top[0]) + fy * (bottom[1] - top[1]);
}

Vector3f TerrainCpuField::SampleNormal(float worldX, float worldY) const
{
    if (!IsValid())
        return Vector3f::UNIT_Z;
    const float dx = CellSizeX();
    const float dy = CellSizeY();
    const float hL = SampleHeight(worldX - dx, worldY);
    const float hR = SampleHeight(worldX + dx, worldY);
    const float hD = SampleHeight(worldX, worldY - dy);
    const float hU = SampleHeight(worldX, worldY + dy);
    Vector3f n(-(hR - hL) / (2.0f * dx), -(hU - hD) / (2.0f * dy), 1.0f);
    const float len = n.Length();
    return len > 1e-6f ? (n / len) : Vector3f::UNIT_Z;
}

float TerrainCpuField::SampleSlopeDeg(float worldX, float worldY) const
{
    const Vector3f n = SampleNormal(worldX, worldY);
    return std::acos(std::clamp(n.z, -1.0f, 1.0f)) * kRadToDeg;
}

std::array<float, 4> TerrainCpuField::SampleSplatWeights(float worldX, float worldY) const
{
    if (splatResolution < 2 || splatRgba8.size() != static_cast<size_t>(splatResolution) * splatResolution * 4u)
        return {1.0f, 0.0f, 0.0f, 0.0f};

    const Vector2f lo = WorldMinXY();
    const float u = std::clamp((worldX - lo.x) / (std::max)(1e-4f, worldSizeXY.x), 0.0f, 1.0f);
    const float v = std::clamp((worldY - lo.y) / (std::max)(1e-4f, worldSizeXY.y), 0.0f, 1.0f);
    const float gx = u * static_cast<float>(splatResolution - 1u);
    const float gy = v * static_cast<float>(splatResolution - 1u);
    const uint32 x0 = (std::min)(static_cast<uint32>(gx), splatResolution - 1u);
    const uint32 y0 = (std::min)(static_cast<uint32>(gy), splatResolution - 1u);
    const uint32 x1 = (std::min)(x0 + 1u, splatResolution - 1u);
    const uint32 y1 = (std::min)(y0 + 1u, splatResolution - 1u);
    const float fx = gx - static_cast<float>(x0);
    const float fy = gy - static_cast<float>(y0);

    const uint8_t* p00 = splatRgba8.data() + (static_cast<size_t>(y0) * splatResolution + x0) * 4u;
    const uint8_t* p10 = splatRgba8.data() + (static_cast<size_t>(y0) * splatResolution + x1) * 4u;
    const uint8_t* p01 = splatRgba8.data() + (static_cast<size_t>(y1) * splatResolution + x0) * 4u;
    const uint8_t* p11 = splatRgba8.data() + (static_cast<size_t>(y1) * splatResolution + x1) * 4u;

    std::array<float, 4> out{};
    float sum = 0.0f;
    for (int c = 0; c < 4; ++c)
    {
        const float a = static_cast<float>(p00[c]) * (1.0f - fx) + static_cast<float>(p10[c]) * fx;
        const float b = static_cast<float>(p01[c]) * (1.0f - fx) + static_cast<float>(p11[c]) * fx;
        out[c] = (a * (1.0f - fy) + b * fy) / 255.0f;
        sum += out[c];
    }
    if (sum > 1e-6f)
    {
        for (float& w : out)
            w /= sum;
    }
    else
    {
        out = {1.0f, 0.0f, 0.0f, 0.0f};
    }
    return out;
}

TerrainSampleResult TerrainCpuField::SampleAll(float worldX, float worldY) const
{
    TerrainSampleResult res;
    res.inside = ContainsWorldXY(worldX, worldY);
    res.height = SampleHeight(worldX, worldY);
    res.normal = SampleNormal(worldX, worldY);
    res.slopeDeg = std::acos(std::clamp(res.normal.z, -1.0f, 1.0f)) * kRadToDeg;
    res.splatWeights = SampleSplatWeights(worldX, worldY);
    int dom = 0;
    for (int i = 1; i < 4; ++i)
    {
        if (res.splatWeights[i] > res.splatWeights[dom])
            dom = i;
    }
    res.dominantLayer = dom;
    return res;
}

// ============================================================================
// Preset Expansion & Heightfield Generation
// ============================================================================

std::vector<TerrainHeightOp> ResolveEffectiveHeightOps(const TerrainRecipe& recipe)
{
    if (!recipe.heightOps.empty() || recipe.preset == "custom")
        return recipe.heightOps;

    std::vector<TerrainHeightOp> ops;
    if (recipe.preset == "flat")
    {
        return ops;
    }
    if (recipe.preset == "alpine_ridge")
    {
        TerrainHeightOp warp;
        warp.op = "domain_warp";
        warp.frequency = 0.0045f;
        warp.octaves = 3;
        warp.strength = 22.0f;
        ops.push_back(warp);

        TerrainHeightOp fbm;
        fbm.op = "fbm";
        fbm.frequency = 0.004f;
        fbm.octaves = 5;
        fbm.amplitude = 46.0f;
        fbm.offset = 6.0f;
        ops.push_back(fbm);

        TerrainHeightOp ridge;
        ridge.op = "ridged";
        ridge.frequency = 0.0075f;
        ridge.octaves = 4;
        ridge.amplitude = 42.0f;
        ridge.sharpness = 1.8f;
        ridge.seedOffset = 71;
        ops.push_back(ridge);

        TerrainHeightOp erode;
        erode.op = "thermal_erosion";
        erode.iterations = 8;
        erode.talusAngleDeg = 40.0f;
        erode.strength = 0.35f;
        ops.push_back(erode);

        TerrainHeightOp flat;
        flat.op = "flatten_disk";
        flat.centerXY = recipe.worldOriginXY;
        flat.radius = 7.0f;
        flat.falloff = 14.0f;
        flat.targetHeight = 0.0f;
        ops.push_back(flat);
        return ops;
    }
    if (recipe.preset == "canyon")
    {
        TerrainHeightOp fbm;
        fbm.op = "fbm";
        fbm.frequency = 0.005f;
        fbm.octaves = 5;
        fbm.amplitude = 34.0f;
        fbm.offset = 18.0f;
        ops.push_back(fbm);

        TerrainHeightOp terrace;
        terrace.op = "terrace";
        terrace.steps = 6;
        terrace.smoothness = 0.22f;
        ops.push_back(terrace);

        TerrainHeightOp path;
        path.op = "flatten_path";
        path.width = 16.0f;
        path.falloff = 14.0f;
        path.targetHeight = 0.0f;
        path.pointsXY = {
            recipe.worldOriginXY + Vector2f(-recipe.worldSizeXY.x * 0.45f, -15.0f),
            recipe.worldOriginXY + Vector2f(0.0f, 0.0f),
            recipe.worldOriginXY + Vector2f(recipe.worldSizeXY.x * 0.45f, 18.0f),
        };
        ops.push_back(path);
        return ops;
    }
    if (recipe.preset == "plateau")
    {
        TerrainHeightOp fbm;
        fbm.op = "fbm";
        fbm.frequency = 0.006f;
        fbm.octaves = 4;
        fbm.amplitude = 26.0f;
        fbm.offset = 10.0f;
        ops.push_back(fbm);

        TerrainHeightOp terrace;
        terrace.op = "terrace";
        terrace.steps = 4;
        terrace.smoothness = 0.14f;
        ops.push_back(terrace);

        TerrainHeightOp flat;
        flat.op = "flatten_disk";
        flat.centerXY = recipe.worldOriginXY;
        flat.radius = 12.0f;
        flat.falloff = 16.0f;
        flat.targetHeight = 0.0f;
        ops.push_back(flat);
        return ops;
    }

    // Default: "nordic_hills"
    TerrainHeightOp warp;
    warp.op = "domain_warp";
    warp.frequency = 0.005f;
    warp.octaves = 3;
    warp.strength = 14.0f;
    ops.push_back(warp);

    TerrainHeightOp fbm;
    fbm.op = "fbm";
    fbm.frequency = 0.006f;
    fbm.octaves = 5;
    fbm.lacunarity = 2.05f;
    fbm.gain = 0.48f;
    fbm.amplitude = 22.0f;
    fbm.offset = 4.0f;
    ops.push_back(fbm);

    TerrainHeightOp ridge;
    ridge.op = "ridged";
    ridge.frequency = 0.0085f;
    ridge.octaves = 4;
    ridge.amplitude = 12.0f;
    ridge.sharpness = 1.6f;
    ridge.seedOffset = 37;
    ops.push_back(ridge);

    TerrainHeightOp erode;
    erode.op = "thermal_erosion";
    erode.iterations = 5;
    erode.talusAngleDeg = 38.0f;
    erode.strength = 0.30f;
    ops.push_back(erode);

    TerrainHeightOp flat;
    flat.op = "flatten_disk";
    flat.centerXY = recipe.worldOriginXY;
    flat.radius = 10.0f;
    flat.falloff = 26.0f;
    flat.targetHeight = 0.0f;
    ops.push_back(flat);
    return ops;
}

namespace
{
bool LoadTerrainBase(const TextureSourceSpec& source, uint32 resolution, bool splat,
    TextureMipPayload& payload, std::atomic<bool>* cancelFlag, std::string& error)
{
    if (source.kind == TextureSourceKind::Procedural)
        return true;

    auto input = CreateTextureSourceFromSpec(source);
    TextureTargetSpec target;
    target.width = target.height = ClampTerrainPowerOfTwo(resolution);
    target.targetFormat = splat ? Surface::FMT_R8G8B8A8 : Surface::FMT_R16_UNORM;
    target.generateMips = false;
    target.isSplatWeights = splat;
    std::atomic<bool> neverCancel{false};
    if (!input || !input->ProducePayload(payload, target, cancelFlag ? *cancelFlag : neverCancel, error) ||
        !payload.IsValid())
    {
        if (error.empty())
            error = splat ? "Invalid terrain splat source." : "Invalid terrain height source.";
        return false;
    }
    if (payload.format != Surface::FMT_R8G8B8A8 && payload.format != Surface::FMT_R8G8B8A8_SRGB &&
        (splat || payload.format != Surface::FMT_R16_UNORM))
    {
        error = splat ? "Expected RGBA8 terrain weights." : "Expected R16 or RGBA8 terrain heights.";
        return false;
    }
    return true;
}
} // namespace

bool GenerateTerrainHeightFieldFromSource(const TerrainRecipe& recipe, TerrainCpuField& outField,
    std::atomic<bool>* cancelFlag, std::string& error)
{
    TextureMipPayload base;
    if (!LoadTerrainBase(recipe.heightSource, recipe.heightmapResolution, false, base, cancelFlag, error))
        return false;
    return GenerateTerrainHeightField(recipe, base.IsValid() ? &base : nullptr, outField, cancelFlag, error);
}

bool GenerateTerrainSplatFromSource(const TerrainRecipe& recipe, TerrainCpuField& field,
    std::atomic<bool>* cancelFlag, std::string& error)
{
    TextureMipPayload base;
    if (!LoadTerrainBase(recipe.splatSource, recipe.splatmapResolution, true, base, cancelFlag, error))
        return false;
    std::vector<uint8_t> weights;
    if (!GenerateTerrainSplatRgba8(recipe, field, base.IsValid() ? &base : nullptr, weights, cancelFlag, error))
        return false;
    field.splatResolution = ClampTerrainPowerOfTwo(recipe.splatmapResolution);
    field.splatRgba8 = std::move(weights);
    return true;
}

std::shared_ptr<const TerrainCpuField> BuildSharedTerrainField(const TerrainRecipe& recipe,
    std::atomic<bool>* cancelFlag, std::string& error)
{
    // Revisions are allocated globally by TerrainComponent. Keep only weak references
    // after publication so scene unload and renderer eviction also release the masks.
    struct Slot
    {
        std::mutex building;
        std::weak_ptr<const TerrainCpuField> field;
    };
    using Key = std::tuple<std::uint64_t, float, float, float>;
    static std::mutex registryMutex;
    static std::map<Key, std::shared_ptr<Slot>> registry;
    std::shared_ptr<Slot> slot;
    if (recipe.revision != 0)
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        for (auto it = registry.begin(); it != registry.end();)
        {
            if (it->second.use_count() == 1 && it->second->field.expired())
                it = registry.erase(it);
            else
                ++it;
        }
        auto& entry = registry[{recipe.revision, recipe.worldOriginXY.x, recipe.worldOriginXY.y, recipe.worldOriginZ}];
        if (!entry) entry = std::make_shared<Slot>();
        slot = entry;
    }
    else
        slot = std::make_shared<Slot>();

    std::lock_guard<std::mutex> building(slot->building);
    error.clear();
    if (auto existing = slot->field.lock()) return existing;
    auto field = std::make_shared<TerrainCpuField>();
    if (!GenerateTerrainHeightFieldFromSource(recipe, *field, cancelFlag, error)) return {};
    const auto begin = std::chrono::steady_clock::now();
    if (!GenerateTerrainSplatFromSource(recipe, *field, cancelFlag, error))
    {
        if (recipe.splatSource.kind == TextureSourceKind::File && error.find("KTX2") != std::string::npos)
            error += " Feature painting needs a CPU-readable splat source. Use an RGBA8 PNG.";
        return {};
    }
    field->timingsMs["splat"] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        slot->field = field;
    }
    return field;
}

bool GenerateTerrainHeightField(const TerrainRecipe& recipe,
    const TextureMipPayload* externalBaseHeight,
    TerrainCpuField& outField,
    std::atomic<bool>* cancelFlag,
    std::string& error)
{
    error.clear();
    const uint32 res = ClampTerrainPowerOfTwo(recipe.heightmapResolution, 64u, 2048u);
    const auto begin = std::chrono::steady_clock::now();
    const size_t count = static_cast<size_t>(res) * res;

    outField = TerrainCpuField{};
    outField.resolution = res;
    outField.worldOriginXY = recipe.worldOriginXY;
    outField.worldOriginZ = recipe.worldOriginZ;
    outField.worldSizeXY = recipe.worldSizeXY;
    outField.minHeight = recipe.minHeight;
    outField.maxHeight = (std::max)(recipe.minHeight + 1.0f, recipe.maxHeight);

    const float heightSpan = outField.maxHeight - outField.minHeight;
    std::vector<float> h(count, 0.0f);

    // 1. Seed from optional external R16_UNORM heightmap base
    if (externalBaseHeight && externalBaseHeight->IsValid())
    {
        if (externalBaseHeight->format == Surface::FMT_R16_UNORM)
        {
            std::vector<uint16_t> resampled;
            const auto* src16 = reinterpret_cast<const uint16_t*>(externalBaseHeight->mips[0].data());
            if (externalBaseHeight->width != res || externalBaseHeight->height != res)
                ResizeR16UnormBilinear(src16, externalBaseHeight->width, externalBaseHeight->height, res, res, resampled);
            else
                resampled.assign(src16, src16 + count);
            for (size_t i = 0; i < count; ++i)
                h[i] = outField.minHeight + (static_cast<float>(resampled[i]) / 65535.0f) * heightSpan;
        }
        else if (externalBaseHeight->format == Surface::FMT_R8G8B8A8 ||
            externalBaseHeight->format == Surface::FMT_R8G8B8A8_SRGB)
        {
            std::vector<uint8_t> resized;
            ResizeRgba8Bilinear(externalBaseHeight->mips[0].data(),
                externalBaseHeight->width, externalBaseHeight->height, res, res, false, false, false, resized);
            for (size_t i = 0; i < count; ++i)
                h[i] = outField.minHeight + (static_cast<float>(resized[i * 4u]) / 255.0f) * heightSpan;
        }
    }

    const Vector2f lo = outField.WorldMinXY();
    const float dx = outField.CellSizeX();
    const float dy = outField.CellSizeY();

    // Domain warp coordinates carried across subsequent noise operators
    std::vector<Vector2f> sampleCoords(count);
    for (uint32 iy = 0; iy < res; ++iy)
    {
        const float wy = lo.y + static_cast<float>(iy) * dy;
        for (uint32 ix = 0; ix < res; ++ix)
        {
            const float wx = lo.x + static_cast<float>(ix) * dx;
            sampleCoords[static_cast<size_t>(iy) * res + ix] = Vector2f(wx, wy);
        }
    }

    const std::vector<TerrainHeightOp> ops = ResolveEffectiveHeightOps(recipe);
    for (size_t opIdx = 0; opIdx < ops.size(); ++opIdx)
    {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
        {
            error = "Cancelled.";
            return false;
        }
        const TerrainHeightOp& op = ops[opIdx];
        const std::uint64_t opSeed = recipe.seed ^ ((static_cast<std::uint64_t>(opIdx) + 1ull) * 0x9e3779b97f4a7c15ull) ^ op.seedOffset;

        if (op.op == "domain_warp")
        {
            for (size_t i = 0; i < count; ++i)
            {
                const Vector2f p = sampleCoords[i];
                const float wx = MeshGen::Fbm2D(Vector2f(p.x * op.frequency, p.y * op.frequency),
                    op.octaves, op.lacunarity, op.gain, opSeed) * 2.0f - 1.0f;
                const float wy = MeshGen::Fbm2D(Vector2f(p.x * op.frequency + 13.7f, p.y * op.frequency - 9.2f),
                    op.octaves, op.lacunarity, op.gain, opSeed + 101u) * 2.0f - 1.0f;
                sampleCoords[i] = Vector2f(p.x + wx * op.strength, p.y + wy * op.strength);
            }
        }
        else if (op.op == "fbm")
        {
            for (size_t i = 0; i < count; ++i)
            {
                const Vector2f p = sampleCoords[i];
                const float n = MeshGen::Fbm2D(Vector2f(p.x * op.frequency, p.y * op.frequency),
                    op.octaves, op.lacunarity, op.gain, opSeed) * 2.0f - 1.0f;
                ApplyBlendValue(h[i], n * op.amplitude + op.offset, op.blend, op.weight);
            }
        }
        else if (op.op == "ridged")
        {
            for (size_t i = 0; i < count; ++i)
            {
                const Vector2f p = sampleCoords[i];
                const float r = MeshGen::Ridged2D(Vector2f(p.x * op.frequency, p.y * op.frequency),
                    op.octaves, op.lacunarity, op.gain, opSeed);
                const float shaped = std::pow(std::clamp(r, 0.0f, 1.0f), op.sharpness);
                ApplyBlendValue(h[i], shaped * op.amplitude + op.offset, op.blend, op.weight);
            }
        }
        else if (op.op == "voronoi")
        {
            for (size_t i = 0; i < count; ++i)
            {
                const Vector2f p = sampleCoords[i];
                const float f1 = MeshGen::Voronoi2D(Vector2f(p.x * op.frequency, p.y * op.frequency),
                    0.9f, false, opSeed);
                ApplyBlendValue(h[i], f1 * op.amplitude + op.offset, op.blend, op.weight);
            }
        }
        else if (op.op == "terrace")
        {
            const float stepHeight = (std::max)(1.0f, heightSpan / static_cast<float>(op.steps));
            for (size_t i = 0; i < count; ++i)
            {
                const float rel = (h[i] - outField.minHeight) / stepHeight;
                const float base = std::floor(rel);
                const float frac = rel - base;
                const float smoothed = SmoothStep(0.5f - op.smoothness * 0.5f, 0.5f + op.smoothness * 0.5f, frac);
                h[i] = outField.minHeight + (base + smoothed) * stepHeight;
            }
        }
        else if (op.op == "thermal_erosion")
        {
            const float talus = std::tan(op.talusAngleDeg * kDegToRad) * (std::max)(dx, dy);
            const float rate = std::clamp(op.strength, 0.01f, 0.5f);
            std::vector<float> delta(count, 0.0f);
            for (int iter = 0; iter < op.iterations; ++iter)
            {
                if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
                {
                    error = "Cancelled.";
                    return false;
                }
                std::fill(delta.begin(), delta.end(), 0.0f);
                for (uint32 iy = 1; iy + 1 < res; ++iy)
                {
                    for (uint32 ix = 1; ix + 1 < res; ++ix)
                    {
                        const size_t idx = static_cast<size_t>(iy) * res + ix;
                        const float ch = h[idx];
                        const size_t nbr[4] = {idx - 1, idx + 1, idx - res, idx + res};
                        float maxDiff = 0.0f;
                        float totalExcess = 0.0f;
                        float diffs[4]{};
                        for (int k = 0; k < 4; ++k)
                        {
                            const float d = ch - h[nbr[k]];
                            if (d > talus)
                            {
                                diffs[k] = d - talus;
                                totalExcess += diffs[k];
                                maxDiff = (std::max)(maxDiff, d);
                            }
                        }
                        if (totalExcess > 1e-6f)
                        {
                            const float transfer = rate * (maxDiff - talus);
                            delta[idx] -= transfer;
                            for (int k = 0; k < 4; ++k)
                            {
                                if (diffs[k] > 0.0f)
                                    delta[nbr[k]] += transfer * (diffs[k] / totalExcess);
                            }
                        }
                    }
                }
                for (size_t i = 0; i < count; ++i)
                    h[i] += delta[i];
            }
        }
        else if (op.op == "flatten_disk")
        {
            const float r0 = op.radius;
            const float r1 = r0 + (std::max)(0.01f, op.falloff);
            for (uint32 iy = 0; iy < res; ++iy)
            {
                const float wy = lo.y + static_cast<float>(iy) * dy;
                for (uint32 ix = 0; ix < res; ++ix)
                {
                    const float wx = lo.x + static_cast<float>(ix) * dx;
                    const float dist = std::hypot(wx - op.centerXY.x, wy - op.centerXY.y);
                    if (dist < r1)
                    {
                        const float mask = 1.0f - SmoothStep(r0, r1, dist);
                        const size_t idx = static_cast<size_t>(iy) * res + ix;
                        h[idx] = h[idx] + (op.targetHeight - h[idx]) * mask;
                    }
                }
            }
        }
        else if (op.op == "stamp_hill")
        {
            const float r1 = op.radius + (std::max)(0.01f, op.falloff);
            for (uint32 iy = 0; iy < res; ++iy)
            {
                const float wy = lo.y + static_cast<float>(iy) * dy;
                for (uint32 ix = 0; ix < res; ++ix)
                {
                    const float wx = lo.x + static_cast<float>(ix) * dx;
                    const float dist = std::hypot(wx - op.centerXY.x, wy - op.centerXY.y);
                    if (dist < r1)
                    {
                        const float t = 1.0f - SmoothStep(0.0f, r1, dist);
                        h[static_cast<size_t>(iy) * res + ix] += op.deltaHeight * t;
                    }
                }
            }
        }
        else if (op.op == "flatten_path" && op.pointsXY.size() >= 2)
        {
            const float halfW = op.width * 0.5f;
            const float outerR = halfW + (std::max)(0.01f, op.falloff);
            const float outerRSq = outerR * outerR;
            for (uint32 iy = 0; iy < res; ++iy)
            {
                const float wy = lo.y + static_cast<float>(iy) * dy;
                for (uint32 ix = 0; ix < res; ++ix)
                {
                    const float wx = lo.x + static_cast<float>(ix) * dx;
                    const Vector2f p(wx, wy);
                    float bestDistSq = outerRSq;
                    for (size_t s = 0; s + 1 < op.pointsXY.size(); ++s)
                    {
                        float segT = 0.0f;
                        bestDistSq = (std::min)(bestDistSq, DistPointToSegmentSq(p, op.pointsXY[s], op.pointsXY[s + 1], segT));
                    }
                    if (bestDistSq < outerRSq)
                    {
                        const float dist = std::sqrt(bestDistSq);
                        const float mask = 1.0f - SmoothStep(halfW, outerR, dist);
                        const size_t idx = static_cast<size_t>(iy) * res + ix;
                        h[idx] = h[idx] + (op.targetHeight - h[idx]) * mask;
                    }
                }
            }
        }
        else if (op.op == "clamp_remap")
        {
            for (size_t i = 0; i < count; ++i)
                h[i] = std::clamp(h[i], op.minVal, op.maxVal);
        }
    }

    if (recipe.HasLandforms())
    {
        std::vector<Vector2f>().swap(sampleCoords);
        outField.timingsMs["base"] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        if (!ApplyTerrainFeatures(recipe, outField, h, cancelFlag, error)) return false;
    }

    // 2. Decode the same R16_UNORM vertices used for both rendering and collision.
    outField.heightUnorm16.resize(count);
    outField.heightMeters.resize(count);
    float actualMin = (std::numeric_limits<float>::max)();
    float actualMax = (std::numeric_limits<float>::lowest)();
    const float invSpan = 1.0f / heightSpan;

    for (size_t i = 0; i < count; ++i)
    {
        const float norm = std::clamp((h[i] - outField.minHeight) * invSpan, 0.0f, 1.0f);
        const uint16_t u16 = static_cast<uint16_t>(std::lround(norm * 65535.0f));
        outField.heightUnorm16[i] = u16;
        const float worldZ = outField.worldOriginZ + outField.minHeight + (static_cast<float>(u16) / 65535.0f) * heightSpan;
        outField.heightMeters[i] = worldZ;
        actualMin = (std::min)(actualMin, worldZ);
        actualMax = (std::max)(actualMax, worldZ);
    }
    outField.actualMinZ = actualMin;
    outField.actualMaxZ = actualMax;
    return true;
}

// ============================================================================
// 4-Layer SplatMap Generation
// ============================================================================

bool GenerateTerrainSplatRgba8(const TerrainRecipe& recipe,
    const TerrainCpuField& heightField,
    const TextureMipPayload* externalBaseSplat,
    std::vector<uint8_t>& outRgba8,
    std::atomic<bool>* cancelFlag,
    std::string& error)
{
    error.clear();
    if (!heightField.IsValid())
    {
        error = "Cannot generate splatmap without a valid TerrainCpuField.";
        return false;
    }

    const uint32 res = ClampTerrainPowerOfTwo(recipe.splatmapResolution, 64u, 2048u);
    const size_t count = static_cast<size_t>(res) * res;
    outRgba8.resize(count * 4u);

    const Vector2f lo = heightField.WorldMinXY();
    const float stepX = res > 1 ? heightField.worldSizeXY.x / static_cast<float>(res - 1u) : 1.0f;
    const float stepY = res > 1 ? heightField.worldSizeXY.y / static_cast<float>(res - 1u) : 1.0f;
    const float curStep = (std::max)(heightField.CellSizeX(), heightField.CellSizeY());

    // 1. Optional external base splatmap
    bool hasExternalBase = false;
    if (externalBaseSplat && externalBaseSplat->IsValid() &&
        (externalBaseSplat->format == Surface::FMT_R8G8B8A8 || externalBaseSplat->format == Surface::FMT_R8G8B8A8_SRGB))
    {
        ResizeRgba8Bilinear(externalBaseSplat->mips[0].data(),
            externalBaseSplat->width, externalBaseSplat->height, res, res, false, false, true, outRgba8);
        hasExternalBase = true;
    }

    if (!hasExternalBase)
    {
        for (uint32 iy = 0; iy < res; ++iy)
        {
            if ((iy & 31u) == 0u && cancelFlag && cancelFlag->load(std::memory_order_relaxed))
            {
                error = "Cancelled.";
                return false;
            }
            const float wy = lo.y + static_cast<float>(iy) * stepY;
            for (uint32 ix = 0; ix < res; ++ix)
            {
                const float wx = lo.x + static_cast<float>(ix) * stepX;
                const float z = heightField.SampleHeight(wx, wy) - heightField.worldOriginZ;
                const float slopeDeg = heightField.SampleSlopeDeg(wx, wy);

                // 3x3 Laplacian concavity (>0 concave valley, <0 convex ridge)
                const float hAvg = 0.25f * (
                    heightField.SampleHeight(wx - curStep, wy) +
                    heightField.SampleHeight(wx + curStep, wy) +
                    heightField.SampleHeight(wx, wy - curStep) +
                    heightField.SampleHeight(wx, wy + curStep)) - heightField.worldOriginZ;
                const float concavity = std::clamp((hAvg - z) / (std::max)(0.25f, curStep * 0.35f), -1.0f, 1.0f);

                float w[4]{};
                for (int layer = 0; layer < 4; ++layer)
                {
                    const auto& rule = recipe.layers[static_cast<size_t>(layer)].splatRule;
                    const float n = MeshGen::Fbm2D(Vector2f(wx * rule.noiseScale, wy * rule.noiseScale), 3, 2.0f, 0.5f,
                        recipe.seed + static_cast<std::uint64_t>(layer + 1) * 7919ull) * 2.0f - 1.0f;
                    const float hMask = RangeMask(z + n * rule.heightFalloff * rule.noiseStrength,
                        rule.heightMin, rule.heightMax, rule.heightFalloff);
                    const float sMask = RangeMask(slopeDeg + n * rule.slopeFalloffDeg * rule.noiseStrength,
                        rule.slopeMinDeg, rule.slopeMaxDeg, rule.slopeFalloffDeg);
                    float cMask = 1.0f;
                    if (std::abs(rule.concavityBias) > 1e-3f)
                        cMask = std::clamp(0.55f + concavity * rule.concavityBias, 0.0f, 1.5f);
                    const float nMod = 1.0f + n * rule.noiseStrength;
                    w[layer] = (std::max)(rule.baseWeight * 0.25f, hMask * sMask * cMask * nMod * rule.weightScale);
                    if (layer == 0 && rule.baseWeight > 0.0f)
                        w[layer] = (std::max)(w[layer], rule.baseWeight * sMask * 0.65f);
                }

                // Steep cliffs dominate when layer 3 is active
                if (w[3] > 0.35f)
                {
                    const float damp = 1.0f - SmoothStep(0.35f, 0.85f, w[3]) * 0.85f;
                    w[0] *= damp;
                    w[1] *= damp;
                    w[2] *= damp;
                }

                NormalizeSplat4(w[0], w[1], w[2], w[3], outRgba8.data() + (static_cast<size_t>(iy) * res + ix) * 4u);
            }
        }
    }

    if (recipe.HasLandforms() &&
        !PaintTerrainFeatures(recipe, heightField, res, outRgba8, cancelFlag, error)) return false;

    // 2. Apply non-destructive splat painting ops
    for (const auto& op : recipe.splatOps)
    {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
        {
            error = "Cancelled.";
            return false;
        }
        const int targetLayer = std::clamp(op.layerIndex, 0, 3);
        if (op.op == "paint_disk")
        {
            const float r0 = op.radius;
            const float r1 = r0 + (std::max)(0.01f, op.falloff);
            for (uint32 iy = 0; iy < res; ++iy)
            {
                const float wy = lo.y + static_cast<float>(iy) * stepY;
                for (uint32 ix = 0; ix < res; ++ix)
                {
                    const float wx = lo.x + static_cast<float>(ix) * stepX;
                    const float dist = std::hypot(wx - op.centerXY.x, wy - op.centerXY.y);
                    if (dist < r1)
                    {
                        const float mask = (1.0f - SmoothStep(r0, r1, dist)) * op.strength;
                        uint8_t* px = outRgba8.data() + (static_cast<size_t>(iy) * res + ix) * 4u;
                        float w[4] = {px[0] / 255.0f, px[1] / 255.0f, px[2] / 255.0f, px[3] / 255.0f};
                        for (int c = 0; c < 4; ++c)
                            w[c] = w[c] * (1.0f - mask) + (c == targetLayer ? mask : 0.0f);
                        NormalizeSplat4(w[0], w[1], w[2], w[3], px);
                    }
                }
            }
        }
        else if (op.op == "paint_path" && op.pointsXY.size() >= 2)
        {
            const float halfW = op.width * 0.5f;
            const float outerR = halfW + (std::max)(0.01f, op.falloff);
            const float outerRSq = outerR * outerR;
            for (uint32 iy = 0; iy < res; ++iy)
            {
                const float wy = lo.y + static_cast<float>(iy) * stepY;
                for (uint32 ix = 0; ix < res; ++ix)
                {
                    const float wx = lo.x + static_cast<float>(ix) * stepX;
                    const Vector2f p(wx, wy);
                    float bestSq = outerRSq;
                    for (size_t s = 0; s + 1 < op.pointsXY.size(); ++s)
                    {
                        float t = 0.0f;
                        bestSq = (std::min)(bestSq, DistPointToSegmentSq(p, op.pointsXY[s], op.pointsXY[s + 1], t));
                    }
                    if (bestSq < outerRSq)
                    {
                        const float mask = (1.0f - SmoothStep(halfW, outerR, std::sqrt(bestSq))) * op.strength;
                        uint8_t* px = outRgba8.data() + (static_cast<size_t>(iy) * res + ix) * 4u;
                        float w[4] = {px[0] / 255.0f, px[1] / 255.0f, px[2] / 255.0f, px[3] / 255.0f};
                        for (int c = 0; c < 4; ++c)
                            w[c] = w[c] * (1.0f - mask) + (c == targetLayer ? mask : 0.0f);
                        NormalizeSplat4(w[0], w[1], w[2], w[3], px);
                    }
                }
            }
        }
    }

    return true;
}

// ============================================================================
// Macro Variation & Procedural Terrain Layer Texture Fallbacks
// ============================================================================

void GenerateMacroVariationRgba8(uint32 resolution, std::uint64_t seed, std::vector<uint8_t>& outRgba8)
{
    const uint32 res = ClampTerrainPowerOfTwo(resolution, 32u, 1024u);
    outRgba8.resize(static_cast<size_t>(res) * res * 4u);
    const float inv = 1.0f / static_cast<float>(res);
    for (uint32 y = 0; y < res; ++y)
    {
        const float v = static_cast<float>(y) * inv;
        for (uint32 x = 0; x < res; ++x)
        {
            const float u = static_cast<float>(x) * inv;
            const float n = TileableFbm(u, v, 4, 4, seed ^ 0x517cc1b727220a95ull);
            const uint8_t b = FloatToByte(n);
            uint8_t* dst = outRgba8.data() + (static_cast<size_t>(y) * res + x) * 4u;
            dst[0] = dst[1] = dst[2] = b;
            dst[3] = 255;
        }
    }
}

bool GenerateProceduralTerrainLayerChannel(const TerrainLayerConfig& layer,
    TextureChannelRole channel,
    uint32 resolution,
    std::uint64_t seed,
    std::vector<uint8_t>& outRgba8,
    std::atomic<bool>* cancelFlag)
{
    const uint32 res = ClampTerrainPowerOfTwo(resolution, 32u, 2048u);
    const size_t count = static_cast<size_t>(res) * res;
    std::vector<float> heightField(count);
    std::vector<float> detailField(count);

    const std::string& recipe = layer.proceduralRecipe;
    const bool isRock = (recipe == "rock" || recipe == "cliff" || recipe == "granite");
    const bool isGravel = (recipe == "gravel" || recipe == "scree" || recipe == "pebble");
    const bool isSoil = (recipe == "soil" || recipe == "mud" || recipe == "dirt");
    const bool isSnow = (recipe == "snow");
    const bool isSand = (recipe == "sand");

    const float inv = 1.0f / static_cast<float>(res);
    for (uint32 y = 0; y < res; ++y)
    {
        if ((y & 31u) == 0u && cancelFlag && cancelFlag->load(std::memory_order_relaxed))
            return false;
        const float v = static_cast<float>(y) * inv;
        for (uint32 x = 0; x < res; ++x)
        {
            const float u = static_cast<float>(x) * inv;
            const float fbm = TileableFbm(u, v, isRock ? 6 : 8, 5, seed);
            float edgeDist = 0.5f;
            float h = fbm;
            float detail = fbm;
            if (isRock)
            {
                const float vor = TileableVoronoi(u, v, 7, seed + 19u, edgeDist);
                const float crack = SmoothStep(0.02f, 0.14f, edgeDist);
                h = std::clamp(fbm * 0.55f + (1.0f - vor * 0.65f) * 0.45f, 0.0f, 1.0f) * (0.45f + 0.55f * crack);
                detail = crack;
            }
            else if (isGravel)
            {
                const float vor = TileableVoronoi(u, v, 18, seed + 31u, edgeDist);
                h = std::clamp((1.0f - vor) * 0.72f + fbm * 0.28f, 0.0f, 1.0f);
                detail = SmoothStep(0.03f, 0.18f, edgeDist);
            }
            else if (isSoil)
            {
                const float clumps = TileableFbm(u, v, 12, 4, seed + 53u);
                h = std::clamp(fbm * 0.6f + clumps * 0.4f, 0.0f, 1.0f);
                detail = clumps;
            }
            else if (isSnow || isSand)
            {
                const float ripple = 0.5f + 0.5f * std::sin((u * 6.0f + fbm * 0.8f) * 2.0f * kPi);
                h = std::clamp(fbm * 0.7f + ripple * 0.3f, 0.0f, 1.0f);
                detail = ripple;
            }
            else
            {
                // Grass / moss blades
                const float blades = TileableFbm(u, v, 24, 3, seed + 79u);
                h = std::clamp(fbm * 0.45f + blades * 0.55f, 0.0f, 1.0f);
                detail = blades;
            }
            heightField[static_cast<size_t>(y) * res + x] = h;
            detailField[static_cast<size_t>(y) * res + x] = detail;
        }
    }

    outRgba8.resize(count * 4u);
    if (channel == TextureChannelRole::Height)
    {
        for (size_t i = 0; i < count; ++i)
        {
            const uint8_t b = FloatToByte(heightField[i]);
            outRgba8[i * 4 + 0] = b;
            outRgba8[i * 4 + 1] = b;
            outRgba8[i * 4 + 2] = b;
            outRgba8[i * 4 + 3] = 255;
        }
        return true;
    }

    if (channel == TextureChannelRole::Normal)
    {
        const float strength = isRock ? 4.5f : (isGravel ? 3.8f : (isSnow ? 1.5f : 2.6f));
        for (uint32 y = 0; y < res; ++y)
        {
            const uint32 ym = (y + res - 1u) & (res - 1u);
            const uint32 yp = (y + 1u) & (res - 1u);
            for (uint32 x = 0; x < res; ++x)
            {
                const uint32 xm = (x + res - 1u) & (res - 1u);
                const uint32 xp = (x + 1u) & (res - 1u);
                const float dhx = (heightField[static_cast<size_t>(y) * res + xp] -
                    heightField[static_cast<size_t>(y) * res + xm]) * strength;
                const float dhy = (heightField[static_cast<size_t>(yp) * res + x] -
                    heightField[static_cast<size_t>(ym) * res + x]) * strength;
                Vector3f n(-dhx, -dhy, 1.0f);
                n.Normalize();
                uint8_t* dst = outRgba8.data() + (static_cast<size_t>(y) * res + x) * 4u;
                dst[0] = FloatToByte(n.x * 0.5f + 0.5f);
                dst[1] = FloatToByte(n.y * 0.5f + 0.5f);
                dst[2] = FloatToByte(n.z * 0.5f + 0.5f);
                dst[3] = 255;
            }
        }
        return true;
    }

    if (channel == TextureChannelRole::Orm)
    {
        for (size_t i = 0; i < count; ++i)
        {
            const float h = heightField[i];
            const float d = detailField[i];
            const float ao = std::clamp(0.55f + 0.45f * h * (0.7f + 0.3f * d), 0.25f, 1.0f);
            const float rough = std::clamp(layer.fallbackRoughness + (0.5f - h) * 0.22f, 0.15f, 0.98f);
            outRgba8[i * 4 + 0] = FloatToByte(ao);
            outRgba8[i * 4 + 1] = FloatToByte(rough);
            outRgba8[i * 4 + 2] = 0;
            outRgba8[i * 4 + 3] = 255;
        }
        return true;
    }

    // Albedo (sRGB-encoded RGBA8)
    const auto& base = layer.fallbackAlbedo;
    for (size_t i = 0; i < count; ++i)
    {
        const float h = heightField[i];
        const float d = detailField[i];
        const float mod = 0.72f + 0.56f * h;
        const float tint = 0.85f + 0.30f * d;
        float r = base[0] * mod * (isSoil ? tint : 1.0f);
        float g = base[1] * mod * ((!isRock && !isGravel && !isSoil && !isSnow && !isSand) ? tint : 1.0f);
        float b = base[2] * mod * (isRock ? tint : 1.0f);
        if (isRock)
        {
            // Darken crevices slightly
            const float crevice = 0.60f + 0.40f * d;
            r *= crevice; g *= crevice; b *= crevice;
        }
        outRgba8[i * 4 + 0] = FloatToSrgbByte(r);
        outRgba8[i * 4 + 1] = FloatToSrgbByte(g);
        outRgba8[i * 4 + 2] = FloatToSrgbByte(b);
        outRgba8[i * 4 + 3] = 255;
    }
    return true;
}

} // namespace Aurora
