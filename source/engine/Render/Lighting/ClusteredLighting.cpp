#include "Core/stdheader.h"
#include "Render/Lighting/ClusteredLighting.h"

#include "Core/CmdSystem.h"
#include "Core/Profiler.h"
#include "Core/FrameCapture.h"
#include "Render/RHI/Renderer.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Pipeline/SceneRenderExtractor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace Aurora
{
namespace
{
struct Options
{
    CVar<bool> enabled{"r.ForwardPlus.Enabled", true, CVarFlags::Engine,
        "Allow clustered lighting on views explicitly requesting it."};
    CVar<bool> low{"r.ForwardPlus.Low", false, CVarFlags::Engine,
        "Use preset defaults of 64 pixel tiles, 16 depth slices and 64 local lights."};
    CVar<int> capacity{"r.ForwardPlus.MaxLocalLights", 0, CVarFlags::Engine, {0, 256},
        "Local lights per view. 0 selects the quality preset."};
    CVar<int> tile{"r.ForwardPlus.TileSize", 0, CVarFlags::Engine,
        [](const int& x) { return x == 0 || (x >= 8 && x <= 128); },
        "Tile edge in pixels, 8..128. 0 selects the quality preset."};
    CVar<int> slices{"r.ForwardPlus.DepthSlices", 0, CVarFlags::Engine, {0, 64},
        "Logarithmic depth slices. 0 selects the quality preset."};
    CVar<int> perTile{"r.ForwardPlus.MaxLightsPerTile", 0, CVarFlags::Engine, {0, 256},
        "Local lights per XY tile and depth slice. 0 keeps all. Mobile budgets 1..8 rank by "
        "priority then peak radiance. Larger budgets and desktop use the view's ranked order."};

    unsigned Capacity(bool lowQuality) const
    {
        return capacity.Get() ? static_cast<unsigned>(capacity.Get()) : (lowQuality ? 64u : 256u);
    }
};
Options& Settings()
{
    static Options options;
    return options;
}

Vector3f ViewRight(const ExtractedCamera& c)
{
    return {c.view._11, c.view._21, c.view._31};
}

Vector3f ViewUp(const ExtractedCamera& c)
{
    return {c.view._12, c.view._22, c.view._32};
}

// Include offscreen origins when the sphere overlaps the view. This uses the
// same symmetric projection as ClusterGrid::Bounds, without requiring depth.
bool VisibleSphere(const ExtractedCamera& c, const Vector3f& p, float r)
{
    if (c.proj._34 != -1.0f || c.proj._44 != 0.0f) return true;
    const float z = p.Dot(c.forward);
    if (z + r < c.nearPlane || z - r > c.farPlane) return false;
    const auto overlaps = [z, r](float d, float scale) {
        return std::abs(d * scale) - z <= r * std::sqrt(1.0f + scale * scale);
    };
    return overlaps(p.Dot(ViewRight(c)), c.proj._11) && overlaps(p.Dot(ViewUp(c)), c.proj._22);
}

void SelectLights(ExtractedRenderScene& frame, bool clustered)
{
    auto& lights = frame.lighting;
    lights.directionalCount = lights.localCount = 0;
    lights.hasLocalBox = false;
    frame.lightRig = {};
    // Sun first, then by priority. Clustered local lights have independent slots.
    for (auto& item : lights.candidates)
    {
        item.slot = -1;
        if (!item.visible) continue;
        const bool directional = item.light.type == LightType::Directional;
        if (clustered && !directional)
        {
            if (lights.localCount < lights.Capacity())
            {
                item.slot = static_cast<int>(lights.localCount++);
                lights.hasLocalBox |= item.light.type == LightType::Box;
            }
            continue;
        }
        const auto index = frame.lightRig.Count();
        if (index >= LightRig::MaxLights) continue;
        item.slot = static_cast<int>(index);
        frame.lightRig.SetLight(index, item.light);
        if (directional) ++lights.directionalCount;
        else ++lights.localCount;
    }
}

struct alignas(16) Params
{
    Vector4f grid, projection, depth, right, up, forward;
};
// RGBA32F columns 0..3 analytic source, 4 emitter right/normal bias,
// 5 conservative bounds, 6..9 atlas projection columns, 10 tile/bias.
using Row = std::array<Vector4f, 11>;
static_assert(sizeof(Params) == 96 && sizeof(Row) == 11 * 16, "cluster shader ABI");

// The sign selects the encoding in both shaders. With <=16 view slots
// the ordinary mask already takes two texels and retains its original ABI.
float MaskStride(const ViewLights& lights)
{
    if (IsMobileRender() && lights.grid.words == 2 && lights.Capacity() > 16) return -2.0f;
    return static_cast<float>(lights.grid.words);
}

unsigned BitCount(unsigned mask)
{
    unsigned count = 0;
    while (mask) { ++count; mask &= mask - 1; }
    return count;
}

bool ReadCounts(const ClusterGrid& grid, const Texture& texture,
    unsigned& peak, std::vector<unsigned>* counts, unsigned compactLights)
{
    const auto size = static_cast<std::size_t>(grid.rows) * grid.columns * grid.slices;
    std::vector<float> values(size * grid.words);
    if (!GRenderDevice->ReadTexture2D(texture, values.data(), sizeof(float) * values.size())) return false;
    peak = 0;
    if (counts) counts->resize(size);
    for (std::size_t i = 0; i < size; ++i)
    {
        const float* bits = values.data() + i * grid.words;
        unsigned count = 0, groups = 0;
        if (compactLights)
        {
            // Integer-valued floats: low pair plus count, then high pair.
            if (grid.words != 2 || !(bits[0] >= 0 && bits[0] < 5 * 65536 &&
                bits[1] >= 0 && bits[1] < 65536) ||
                std::floor(bits[0]) != bits[0] || std::floor(bits[1]) != bits[1])
                return false;
            const unsigned header = static_cast<unsigned>(bits[0]);
            count = header >> 16;
            unsigned indices = (header & 65535u) | (static_cast<unsigned>(bits[1]) << 16);
            unsigned previous = 0;
            for (unsigned j = 0; j < count; ++j)
            {
                const unsigned slot = indices & 255u;
                if (slot >= compactLights || (j && slot <= previous)) return false;
                previous = slot;
                indices >>= 8;
            }
            if (indices) return false;
        }
        else
        {
            for (unsigned word = 1; word < grid.words; ++word)
            {
                if (!(bits[word] >= 0.0f && bits[word] <= 65535.0f) || std::floor(bits[word]) != bits[word])
                    return false;
                count += BitCount(static_cast<unsigned>(bits[word]));
                if (bits[word] != 0.0f) groups |= 1u << (word - 1);
            }
            if (bits[0] != static_cast<float>(groups)) return false;
        }
        if (counts) (*counts)[i] = count;
        peak = (std::max)(peak, count);
    }
    return true;
}
} // namespace

void RegisterForwardPlusCVars() { Settings(); }

bool ClusterGrid::Configure(const ExtractedCamera& c, unsigned w, unsigned h, bool low)
{
    if (!w || !h || w > 32768u || h > 32768u ||
        !(c.nearPlane > 0 && c.farPlane > c.nearPlane && std::isfinite(c.farPlane)) ||
        c.proj._34 != -1.0f || c.proj._44 != 0.0f || c.proj._31 != 0.0f || c.proj._32 != 0.0f ||
        !(c.proj._11 > 0 && c.proj._22 > 0)) return false;
    width = w;
    height = h;
    const auto& settings = Settings();
    tile = settings.tile.Get() ? static_cast<unsigned>(settings.tile.Get()) : (low ? 64u : 32u);
    words = 1u + (settings.Capacity(low) + 15u) / 16u;
    slices = settings.slices.Get() ? static_cast<unsigned>(settings.slices.Get()) : (low ? 16u : 24u);
    columns = (w + tile - 1) / tile;
    rows = (h + tile - 1) / tile;
    nearZ = c.nearPlane;
    invProjX = 1.0f / c.proj._11;
    invProjY = 1.0f / c.proj._22;
    logScale = static_cast<float>(slices) / std::log2(c.farPlane / nearZ);
    return std::isfinite(logScale) && logScale > 0;
}

void ClusterGrid::TransformLight(const ExtractedCamera& camera, const AnalyticLight& light,
    Vector4f& sphere, Vector4f& axisAndPeak)
{
    const auto right = ViewRight(camera), up = ViewUp(camera);
    const auto p = light.position - camera.eye;
    sphere = {p.Dot(right), p.Dot(up), p.Dot(camera.forward), light.range};
    Vector3f axis = Vector3f::ZERO;
    if (light.type == LightType::Spot)
    {
        axis = light.directionToLight;
        axis.Normalize();
        axis *= -1.0f;
    }
    const auto& c = light.color;
    axisAndPeak = {axis.Dot(right), axis.Dot(up), axis.Dot(camera.forward),
        light.intensity * (std::max)(c.x, (std::max)(c.y, c.z))};
}

void ClusterGrid::FitLightDepth(const ExtractedCamera& camera, const ViewLights& lights)
{
    // Keep the camera projection intact. Both shader stages use this same log interval.
    // Pixels beyond it clamp to an end slice, where the range test rejects every light.
    float lo = camera.farPlane, hi = camera.nearPlane;
    for (const auto& item : lights.candidates)
    {
        const auto& light = item.light;
        if (item.slot < 0 || light.type == LightType::Directional) continue;
        const auto bounds = light.BoundingSphere();
        const float depth = (Vector3f(bounds.x, bounds.y, bounds.z) - camera.eye).Dot(camera.forward);
        const float radius = (std::max)(0.05f, bounds.w) + 0.001f;
        lo = (std::min)(lo, depth - radius);
        hi = (std::max)(hi, depth + radius);
    }
    lo = (std::max)(lo, camera.nearPlane);
    hi = (std::min)(hi, camera.farPlane);
    if (hi > lo + 0.05f)
    {
        nearZ = lo;
        logScale = static_cast<float>(slices) / std::log2(hi / lo);
    }
}

unsigned ClusterGrid::Slice(float depth) const
{
    const float layer = std::log2((std::max)(depth, nearZ) / nearZ) * logScale;
    return static_cast<unsigned>(std::clamp(layer, 0.0f, static_cast<float>(slices - 1)));
}

void ClusterGrid::Bounds(unsigned x, unsigned y, unsigned z, Vector3f& lo, Vector3f& hi) const
{
    const auto edge = [this](unsigned i, unsigned size) {
        return 2.0f * static_cast<float>((std::min)(size, i * tile)) / static_cast<float>(size) - 1.0f;
    };
    const float left = edge(x, width) * invProjX, right = edge(x + 1, width) * invProjX;
    const float top = -edge(y, height) * invProjY, bottom = -edge(y + 1, height) * invProjY;
    const float a = nearZ * std::exp2(static_cast<float>(z) / logScale);
    const float b = nearZ * std::exp2(static_cast<float>(z + 1) / logScale);
    lo = {(std::min)(left*a, left*b), (std::min)(bottom*a, bottom*b), a};
    hi = {(std::max)(right*a, right*b), (std::max)(top*a, top*b), b};
}

void ResolveViewLights(const Scene& scene, ExtractedRenderScene& frame,
    const PostProcessComponent& post, bool eligible)
{
    auto& v = frame.lighting;
    const auto* env = frame.environment;
    const bool physical = env && env->mode_ == SceneEnvironmentMode::PhysicalSky;
    v.requested = post.forwardPlus_.enabled;
    v.low = Settings().low.Get();
    v.localCapacity = Settings().Capacity(v.low);
    v.maxLightsPerTile = static_cast<unsigned>(Settings().perTile.Get());
    v.modern = eligible && (v.requested || physical || post.csm_.enabled);
    v.forward = frame.camera.forward;
    if (!v.modern)
    {
        if (v.requested) v.fallback = "unsupported_view";
        for (std::size_t i = 0; i < frame.lightRig.Count(); ++i)
        {
            auto& item = v.candidates[i];
            item.slot = static_cast<int>(i);
            if (item.light.type == LightType::Directional) ++v.directionalCount;
            else ++v.localCount;
        }
        return;
    }

    const bool explicitSun = env && !env->sunNode_.empty();
    const auto* desired = explicitSun ? scene.FindByPath(env->sunNode_) : nullptr;
    frame.hasPrimaryLight = frame.primaryLightCastsShadow = false;
    frame.primaryLight = {};
    for (auto& item : v.candidates)
    {
        if (item.light.type != LightType::Directional)
        {
            const auto relative = item.light.position - frame.camera.eye;
            const auto sphere = item.light.BoundingSphere();
            item.visible = VisibleSphere(frame.camera,
                Vector3f(sphere.x, sphere.y, sphere.z) - frame.camera.eye, sphere.w);
            // Group distances into bounded one-metre bins before the stable ID tie-break.
            item.distanceBin = static_cast<unsigned>((std::min)(65535.0f, std::sqrt(relative.LengthSQ())));
            v.visibleLocal += item.visible;
            v.localShadows += item.castsShadow;
            continue;
        }
        if (v.sunId != InvalidNodeId || (explicitSun && (!desired || desired->Id() != item.id))) continue;
        const auto* light = scene.FindById(item.id)->GetComponent<LightComponent>();
        v.sunId = item.id;
        frame.hasPrimaryLight = true;
        frame.primaryLight = item.light;
        frame.primaryLightCastsShadow = item.castsShadow;
        frame.shadowBoundsRadius = light->shadowBoundsRadius_;
        frame.shadowFocusDistance = light->shadowFocusDistance_;
        frame.shadowNormalBias = light->shadowNormalBias_;
        frame.shadowDepthBias = light->shadowBias_;
        frame.shadowTexelSnapping = light->shadowTexelSnapping_;
    }
    v.invalidSun = (explicitSun || physical || post.csm_.enabled) && !frame.hasPrimaryLight;
    if (explicitSun && v.invalidSun)
    {
        // With one directional, the unresolved sun must not reappear as an
        // unattenuated fill in either the clustered or four-slot fallback.
        // Keep independent directional fills in authored multi-light rigs.
        const auto directional = [](const ViewLight& l) { return l.light.type == LightType::Directional; };
        auto single = std::find_if(v.candidates.begin(), v.candidates.end(), directional);
        if (single != v.candidates.end() && std::none_of(single + 1, v.candidates.end(), directional))
            single->visible = false;
    }
    std::sort(v.candidates.begin(), v.candidates.end(), [&](const ViewLight& a, const ViewLight& b) {
        if (a.id == v.sunId || b.id == v.sunId) return a.id != b.id && a.id == v.sunId;
        if (a.visible != b.visible) return a.visible;
        if (a.priority != b.priority) return a.priority > b.priority;
        const bool da = a.light.type == LightType::Directional, db = b.light.type == LightType::Directional;
        if (da != db) return da;
        if (a.distanceBin != b.distanceBin) return a.distanceBin < b.distanceBin;
        return a.id < b.id;
    });
    for (std::size_t i = 0; i < v.candidates.size(); ++i) frame.rankedLights[i] = v.candidates[i].id;
    // Decide before shadow preparation. A disabled view must never allocate or
    // draw a local atlas that the four-light fallback cannot sample.
    if (v.requested && !Settings().enabled.Get()) v.fallback = "disabled";
    SelectLights(frame, v.requested && v.fallback.empty());
}

bool ViewLights::UseCompactPass() const
{
    // The automatic PCF presets select 9 or 25 taps. Only an explicit
    // four-tap setting selects this shader, regardless of cascade count.
    return IsMobileRender() && CanUseCompactIterator() && ShadowPcfSamples(0) == 4u;
}

bool ViewLights::Bind(const ShaderProgram& program, ShaderProgram::Parameters& view,
    ShaderProgram::Parameters& material, const LightRig& rig, unsigned mask, bool receiveShadow) const
{
    if (!rig.Bind(program, view)) return false;
    const auto control = program.Find(ShaderScope::View, "ClusterControl");
    if (!control) return !modern;
    const float count = active ? static_cast<float>(localCount) : 0.0f;
    const auto atlas = program.FindShaderResource(ShaderValueType::Texture2D, "LocalShadowAtlas");
    if (atlas && !material.SetTexture(atlas, active ? localAtlas : nullptr)) return false;
    const auto receiver = program.Find(ShaderScope::View, "LightReceiver");
    if (receiver && !view.Set(receiver, Receiver(mask, receiveShadow))) return false;
    const auto bindHair = [&](const HairShadowMap& map, const char* params, const char* x,
                              const char* y, const char* w, const char* depth, const char* transmission) {
        const auto hairParams = program.Find(ShaderScope::View, params);
        if (!hairParams) return true;
        const bool enabled = active && receiveShadow && map.depth && map.transmission &&
            map.params.x > 0 && map.params.y > 0 && map.params.w > 0;
        // Parameters persist across draws. Drop both borrowed textures even
        // when the map is disabled after having been bound in a previous view.
        return view.Set(hairParams, enabled ? map.params : Vector4f(0,0,0,0)) &&
            material.SetTexture(program.FindShaderResource(ShaderValueType::Texture2D, depth),
                enabled ? map.depth : nullptr) &&
            material.SetTexture(program.FindShaderResource(ShaderValueType::Texture2D, transmission),
                enabled ? map.transmission : nullptr) &&
            (!enabled || (view.Set(program.Find(ShaderScope::View, x), map.x) &&
                          view.Set(program.Find(ShaderScope::View, y), map.y) &&
                          view.Set(program.Find(ShaderScope::View, w), map.w)));
    };
    if (!bindHair(hairShadows[0], "HairParams0", "HairX0", "HairY0", "HairW0", "HairDepth0", "HairTransmission0") ||
        !bindHair(hairShadows[1], "HairParams1", "HairX1", "HairY1", "HairW1", "HairDepth1", "HairTransmission1"))
        return false;
    float mode = modern ? 1.0f : 0.0f;
    if (IsMobileRender() && CanUseCompactIterator()) mode = 2.0f;
    return view.Set(control, Vector4f(mode, sunId != InvalidNodeId ? 1.0f : 0.0f,
               count, static_cast<float>(grid.tile))) &&
        view.Set(program.Find(ShaderScope::View, "ClusterDepth"),
            Vector4f(grid.nearZ, grid.logScale, static_cast<float>(grid.slices), MaskStride(*this))) &&
        view.Set(program.Find(ShaderScope::View, "ClusterView"),
            Vector4f(forward.x, forward.y, forward.z, static_cast<float>(grid.rows))) &&
        material.SetTexture(program.FindShaderResource(ShaderValueType::Texture2D, "ClusterLights"), table) &&
        material.SetTexture(program.FindShaderResource(ShaderValueType::Texture2D, "ClusterMasks"), masks);
}

struct ClusteredLighting::State
{
    std::unique_ptr<GPUShaderObject> shader;
    std::unique_ptr<GPUBuffer> params;
    std::unique_ptr<Texture> table, masks;
    ClusterGrid grid;
    std::vector<Row> uploaded;
    bool empty = true;
    std::unique_ptr<GPUShaderObject> viewShader;
    bool pretransform = false;
    Params builtParams{};
    bool canReuse = false;

    unsigned CompactLightCount() const
    {
        if (IsMobileRender() && builtParams.depth.w < 0) return static_cast<unsigned>(uploaded.size());
        return 0;
    }

    bool Prepare(IShaderAssetLibrary& assets, const ViewLights& lights, std::string& error)
    {
        const auto& g = lights.grid;
        if (!shader)
        {
            const auto asset = assets.Load("cluster-build", error);
            if (!asset || asset->compute.bytecode.empty()) return false;
            shader = GRenderDevice->CreateShaderStage(ShaderStage::Compute, asset->id,
                asset->compute.bytecode.data(), asset->compute.bytecode.size());
            if (!shader) return false;
        }
        // Keep the ordinary shader and its original table layout for projectors,
        // local shadow maps and older asset sets. A change invalidates reuse
        // even if the transformed data happens to be bit-identical.
        bool useView = IsMobileRender() && lights.PointSpotOnly();
        if (useView && !viewShader && assets.Contains("cluster-build-pretransform"))
        {
            std::string detail;
            const auto asset = assets.Load("cluster-build-pretransform", detail);
            if (asset && !asset->compute.bytecode.empty())
                viewShader = GRenderDevice->CreateShaderStage(ShaderStage::Compute, asset->id,
                    asset->compute.bytecode.data(), asset->compute.bytecode.size());
        }
        useView = useView && viewShader;
        if (pretransform != useView) canReuse = false;
        pretransform = useView;
        if (!params)
        {
            GPUBufferDesc cb{};
            cb.byteSize = sizeof(Params);
            cb.usage = GPUBufferUsage::Dynamic;
            cb.bindFlags = GPU_BUFFER_BIND_CONSTANT;
            params = GRenderDevice->CreateBuffer(cb);
            if (!params) return false;
        }
        const unsigned tableRows = ((lights.Capacity() + 15) / 16) * 16;
        if (!table || table->GetDesc().nHeight != tableRows)
        {
            // At 512m a half-float can move the centre of a small lamp by 25 cm.
            // FP32 preserves narrow beams and the shadow projection.
            Texture::Desc desc{};
            desc.nWidth = static_cast<unsigned>(std::tuple_size<Row>::value);
            desc.nHeight = tableRows;
            desc.nDepth = desc.nMipLevels = 1;
            desc.nUsage = Surface::USAGE_DEFAULT;
            desc.nFormat = Surface::FMT_A32B32G32R32F;
            desc.bDynamic = 1;
            table = GRenderDevice->CreateUploadTexture(desc);
            uploaded.clear();
            if (!table) return false;
        }
        if (!masks || grid.columns != g.columns || grid.rows != g.rows || grid.slices != g.slices || grid.words != g.words)
        {
            canReuse = false;
            Texture::Desc desc{};
            desc.nWidth = g.columns * g.words;
            desc.nHeight = g.rows * g.slices;
            desc.nDepth = desc.nMipLevels = 1;
            desc.nFormat = Surface::FMT_R32F;
            masks = GRenderDevice->CreateComputeTexture(desc);
            if (!masks)
            {
                table.reset();
                return false;
            }
        }
        grid = g;
        return true;
    }

    bool Upload(const ExtractedRenderScene& frame)
    {
        const auto& lights = frame.lighting;
        std::vector<Row> data(lights.localCount);
        for (const auto& item : lights.candidates)
        {
            const auto& l = item.light;
            if (l.type == LightType::Directional || item.slot < 0) continue;
            const auto p = l.position - frame.camera.eye;
            const auto& d = l.directionToLight;
            auto& row = data[item.slot];
            const auto sphere = l.BoundingSphere();
            const auto& eye = frame.camera.eye;
            row[0] = {p.x, p.y, p.z, static_cast<float>(l.type)};
            row[1] = {d.x, d.y, d.z, (std::max)(l.radius, 0.01f)};
            row[2] = {l.color.x, l.color.y, l.color.z, l.intensity};
            row[3] = l.ShapeAndMask();
            if (IsMobileRender())
            {
                // An FP32 integer holds the 16 receiver bits and 8 priority bits exactly.
                // Zero priority byte is reserved for an empty ranking key in cluster-build.
                const unsigned rank = static_cast<unsigned>(std::clamp(item.priority, -100, 100) + 101);
                row[3].w += static_cast<float>(rank << 16);
            }
            row[4] = {l.right.x, l.right.y, l.right.z, item.shadowTile < 0 ? -1.0f : l.shadowNormalBias};
            row[5] = {sphere.x-eye.x, sphere.y-eye.y, sphere.z-eye.z, sphere.w};
            if (item.shadowTile >= 0)
            {
                const auto* m = item.worldToShadow.m;
                for (unsigned k = 0; k < 4; ++k)
                    row[6+k] = {m[k], m[4+k], m[8+k], m[12+k]};
                const unsigned tile = static_cast<unsigned>(item.shadowTile);
                row[10] = {float((tile % lights.shadowColumns) * lights.tileSize),
                    float((tile / lights.shadowColumns) * lights.tileSize), float(lights.tileSize), l.shadowBias};
            }
            else
                for (unsigned k = 6; k < row.size(); ++k) row[k] = {0,0,0,0};
            // Column 5 is compute-only. Column 6 is unused without a shadow atlas.
            // The world-space analytic rows sampled by the PS stay untouched.
            if (pretransform) ClusterGrid::TransformLight(frame.camera, l, row[5], row[6]);
        }
        unsigned first = 0, end = lights.localCount;
        const auto same = [&](unsigned i) {
            return i < uploaded.size() && std::memcmp(&uploaded[i], &data[i], sizeof(Row)) == 0;
        };
        while (first < end && same(first)) ++first;
        while (end > first && same(end - 1)) --end;
        // A shorter, otherwise identical prefix also changes the set of candidates.
        canReuse = canReuse && first == end && uploaded.size() == data.size();
        if (first < end)
        {
            // If the upload fails, the next frame must restore every row.
            uploaded.clear();
            if (!GRenderDevice->UploadTextureRows(*table, 0, first, end - first,
                    {data.data() + first, (end - first) * sizeof(Row), sizeof(Row)}))
                return false;
        }
        uploaded = std::move(data);
        return true;
    }

    bool Dispatch(ExtractedRenderScene& frame)
    {
        const auto& c = frame.camera;
        const auto right = ViewRight(c), up = ViewUp(c);
        const auto& g = grid;
        const Params data{
            {float(g.columns), float(g.rows), float(g.slices), float(g.tile)},
            {float(g.width), float(g.height), g.invProjX, g.invProjY},
            {g.nearZ, g.logScale, float(frame.lighting.localCount), MaskStride(frame.lighting)},
            {right.x, right.y, right.z, 0}, {up.x, up.y, up.z, 0},
            {c.forward.x, c.forward.y, c.forward.z, float(frame.lighting.maxLightsPerTile)}};
        const bool reused = canReuse && std::memcmp(&builtParams, &data, sizeof(data)) == 0;
        frame.lighting.pretransformed = pretransform;
        frame.lighting.reused = reused;
        if (FrameCapture::Active())
            FrameCapture::Clusters(frame.lighting.localCount, g.words, pretransform, reused);
        if (reused) return true;
        if (!GRenderDevice->UpdateBuffer(*params, &data, sizeof(data))) return false;
        const ComputeBufferBinding cb{0, params.get()};
        const ComputeTextureBinding srv{0, TextureView{table.get(), TextureView::kAllMips, 0}};
        const ComputeRWTextureBinding uav{0, masks.get(), 0, 0};
        ComputeDispatchDesc d{};
        d.shader = pretransform ? viewShader.get() : shader.get();
        d.constantBuffers = &cb;
        d.constantCount = 1;
        d.srvTextures = &srv;
        d.srvTextureCount = 1;
        d.uavTextures = &uav;
        d.uavTextureCount = 1;
        d.groupCountX = (g.columns + 3) / 4;
        d.groupCountY = g.rows;
        d.groupCountZ = g.slices;
        d.recordInFrame = true;
        d.debugName = "ClusterBuild";
        if (!GRenderDevice->DispatchCompute(d)) return false;
        if (IsMobileRender()) builtParams = data;
        return true;
    }
};

ClusteredLighting::ClusteredLighting() = default;
ClusteredLighting::~ClusteredLighting() = default;

void ClusteredLighting::Build(IShaderAssetLibrary& assets, ExtractedRenderScene& frame,
    unsigned width, unsigned height, bool hdr, bool exact)
{
    // Invalidate before any early return or exception, including an empty
    // light table. Only a successful build below can publish or reuse masks.
    if (IsMobileRender() && state_)
    {
        state_->canReuse = !state_->empty;
        state_->empty = true;
    }
    auto& v = frame.lighting;
    v.pretransformed = v.reused = false;
    v.supported = GRenderDevice->SupportsCompute() && assets.Contains("cluster-build") &&
        GRenderDevice->SupportsTextureFormat(Surface::FMT_R32F) &&
        GRenderDevice->SupportsTextureFormat(Surface::FMT_A32B32G32R32F);
    if (!v.modern || !v.requested) return;
    GA_PROFILE_SCOPE_CAT("ClusterBuild", ProfileCategory::Render);
    std::string detail;
    if (!v.fallback.empty()) return;
    if (!hdr) v.fallback = "requires_hdr";
    else if (!v.supported) v.fallback = "unsupported_device_or_shader";
    else if (!v.grid.Configure(frame.camera, width, height, v.low)) v.fallback = "unsupported_projection";
    else
    {
        if (!state_) state_ = std::make_unique<State>();
        auto& s = *state_;
        if (!v.localCount)
        {
            s.empty = true;
            v.active = true;
            v.maxClusterLights = 0;
            return;
        }
        if (IsMobileRender())
        {
            v.grid.FitLightDepth(frame.camera, v);
            if (v.maxLightsPerTile > 0 && v.maxLightsPerTile <= 4 && v.Capacity() > 16)
                v.grid.words = 2;
        }
        if (!s.Prepare(assets, v, detail)) v.fallback = detail.empty() ? "cluster_allocation_failed" : detail;
        else if (!s.Upload(frame)) v.fallback = "light_upload_failed";
        else if (!s.Dispatch(frame)) v.fallback = "cluster_dispatch_failed";
        else
        {
            v.active = true;
            v.table = s.table.get();
            v.masks = s.masks.get();
            unsigned peak = 0;
            if (exact && !ReadCounts(v.grid, *v.masks, peak, nullptr, s.CompactLightCount())) return;
            if (exact) v.maxClusterLights = static_cast<int>(peak);
            s.empty = false;
            return;
        }
    }
    v.localAtlas = nullptr;
    v.shadowTiles = v.shadowColumns = v.tileSize = 0;
    for (auto& light : v.candidates) light.shadowTile = -1;
    SelectLights(frame, false);
}

bool ClusteredLighting::Export(std::vector<std::uint8_t>& rgba, unsigned& width, unsigned& height,
    float& minimum, float& maximum, std::string& error) const
{
    if (!state_ || state_->empty || !state_->masks)
    {
        error = "No clustered light mask available.";
        return false;
    }
    const auto& grid = state_->grid;
    std::vector<unsigned> counts;
    unsigned peak;
    if (!ReadCounts(grid, *state_->masks, peak, &counts, state_->CompactLightCount()))
    {
        if (IsMobileRender()) state_->empty = true;
        error = "Invalid cluster mask or failed GPU readback.";
        return false;
    }
    // Adjacent depth slices left to right, then top to bottom.
    const unsigned across = grid.slices == 24 ? 6u : (std::min)(4u, grid.slices);
    width = grid.columns * across;
    height = grid.rows * ((grid.slices + across - 1) / across);
    minimum = static_cast<float>(*std::min_element(counts.begin(), counts.end()));
    maximum = static_cast<float>(peak);
    rgba.assign(static_cast<std::size_t>(width) * height * 4, 0u);
    for (unsigned z = 0; z < grid.slices; ++z)
        for (unsigned y = 0; y < grid.rows; ++y)
            for (unsigned x = 0; x < grid.columns; ++x)
            {
                const unsigned n = counts[(z * grid.rows + y) * grid.columns + x];
                const float t = (std::min)(1.0f, std::log2(1.0f + n) / 6.0f);
                const auto row = static_cast<std::size_t>(z / across * grid.rows + y);
                const auto pos = (row * width + z % across * grid.columns + x) * 4;
                rgba[pos] = static_cast<std::uint8_t>(t * 255);
                rgba[pos+1] = static_cast<std::uint8_t>((1 - std::abs(2*t - 1)) * 180);
                rgba[pos+2] = static_cast<std::uint8_t>((1 - t) * 64);
                rgba[pos+3] = 255;
            }
    return true;
}
} // namespace Aurora
