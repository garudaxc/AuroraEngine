#include "Core/stdheader.h"
#include "Core/CmdSystem.h"
#include "Core/Profiler.h"
#include "Render/Lighting/DirectionalShadow.h"
#include "Render/Lighting/ClusteredLighting.h"
#include "Render/RHI/Renderer.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Aurora
{
namespace
{
bool ValidSlopeBias(const float& factor)
{
    const double scaled = std::round(double(factor) * 1000.0);
    return scaled >= (std::numeric_limits<int>::min)() && scaled <= (std::numeric_limits<int>::max)();
}

struct DirectionalShadowCVars
{
    CVar<std::int32_t> quality{"r.Shadow.CSM.Quality", 2, CVarFlags::Engine,
        {0, 2}, "Requested cascades: 0 single map, 1 two 1024 tiles, 2 four 2048 tiles."};
    CVar<std::int32_t> debug{"r.Shadow.CSM.Debug", 0, CVarFlags::Engine,
        {0, 3}, "Cascade visualization: 0 lit, 1 level, 2 transition, 3 visibility."};
    CVar<std::int32_t> maxSize{"r.Shadow.Directional.MaxSize", 8192, CVarFlags::Engine, {32, 8192},
        "Upper bound on the side of the complete shadow texture, including all cascades."};
    CVar<std::int32_t> pcfSamples{"r.Shadow.Directional.PcfSamples", 0, CVarFlags::Engine,
        [](const std::int32_t& n) { return n == 0 || n == 1 || n == 4 || n == 9 || n == 25; },
        "Depth comparisons per shadow level (1, 4, 9, 25). 0 selects 9 for two cascades and 25 otherwise."};
    // The projection needs room for its two-texel border on both sides.
    CVar<std::int32_t> mapSize{"r.Shadow.Directional.MapSize", DirectionalShadowPass::MapSize, CVarFlags::Engine,
        {5, 8192}, "Directional shadow map size in texels. Applies when the directional shadow pass is created."};
    CVar<std::int32_t> depthBias{"r.Shadow.Directional.DepthBias", 2, CVarFlags::Engine,
        "Constant depth bias. Applies when the directional shadow pass is created."};
    CVar<float> slopeBias{"r.Shadow.Directional.SlopeScaledDepthBias", 2.0f, CVarFlags::Engine, ValidSlopeBias,
        "Slope-scaled depth bias. Applies when the directional shadow pass is created."};
    CVar<float> normalBias{"r.Shadow.Directional.NormalBias", 1.5f, CVarFlags::Engine,
        {0.0f, 8.0f}, "Directional shadow normal-offset bias in shadow texels."};
    CVar<float> receiverDepthBias{"r.Shadow.Directional.ReceiverDepthBias", 0.00025f, CVarFlags::Engine,
        {0.0f, 0.01f}, "Directional shadow receiver depth bias in NDC depth units."};
};

DirectionalShadowCVars& GetDirectionalShadowCVars()
{
    static DirectionalShadowCVars variables;
    return variables;
}

bool CanCast(const ShadowCasterDraw& caster)
{
    const auto& draw = caster.draw;
    if (draw.InstanceBuffer && draw.InstanceCount == 0)
        return false;
    return draw.GeometryBuffer && draw.mVertexFactory && draw.IndexCount > 0 &&
        (draw.PrimType == RenderOperator::PT_TRIANGLELIST || draw.PrimType == RenderOperator::PT_TRIANGLESTRIP);
}
} // namespace

void RegisterDirectionalShadowCVars()
{
    GetDirectionalShadowCVars();
}

unsigned ShadowCascadeQuality() { return static_cast<unsigned>(GetDirectionalShadowCVars().quality.Get()); }
unsigned ShadowCascadeDebugMode() { return static_cast<unsigned>(GetDirectionalShadowCVars().debug.Get()); }

unsigned ShadowMaxSize()
{
    const auto cap = static_cast<unsigned>(GetDirectionalShadowCVars().maxSize.Get());
    const auto device = GRenderDevice ? GRenderDevice->GetCapabilities().maxTexture2DSize : 0u;
    return device ? (std::min)(device, cap) : cap;
}

unsigned ShadowCascadeTileSize(unsigned quality)
{
    if (!quality) return 0;
    return (std::min)(quality == 1 ? 1024u : 2048u, ShadowMaxSize() / 2u);
}

unsigned ShadowPcfSamples(unsigned cascadeCount)
{
    const auto requested = static_cast<unsigned>(GetDirectionalShadowCVars().pcfSamples.Get());
    return requested ? requested : (cascadeCount == 2 ? 9u : 25u);
}

unsigned DirectionalShadowPass::GetMapSize() const
{
    return (std::min)(mapSize_, ShadowMaxSize());
}

bool ShadowDepthProgram::Bind(const std::shared_ptr<const ShaderAsset>& asset,
    const CVertexFactory* factory, std::string& error)
{
    Reset();
    auto program = std::make_unique<ShaderProgram>();
    if (!asset || asset->pass != ShadowCasterPass || !program->Create(asset, error) ||
        (factory && !program->Prepare(*factory)))
    {
        if (error.empty())
            error = "Failed to prepare depth shader program.";
        return false;
    }
    view_ = program->MakeParameters(ShaderScope::View);
    material_ = program->MakeParameters(ShaderScope::Material);
    object_ = program->MakeParameters(ShaderScope::Draw);
    viewProj_ = program->Find(ShaderScope::View, "ShadowWorldToClip");
    world_ = program->Find(ShaderScope::Draw, "World");
    opacity_ = program->FindShaderResource(ShaderValueType::Texture2D, "BaseTexture");
    if (opacity_)
    {
        cutoff_ = program->Find(ShaderScope::Material, "AlphaCutoff");
        factors_ = program->Find(ShaderScope::Material, "UseMaterialFactors");
        baseColor_ = program->Find(ShaderScope::Material, "BaseColorFactor");
        redCoverage_ = program->Find(ShaderScope::Material, "ShadowCoverageRed");
        sampler_ = program->FindShaderResource(ShaderValueType::Sampler, "BaseSampler");
        constexpr SamplerDesc wrap{TextureFilter::Linear, TextureAddress::Wrap,
            TextureAddress::Wrap, TextureAddress::Wrap, 4};
        if (!cutoff_ || !factors_ || !baseColor_ || !material_.SetSampler(sampler_, &wrap) ||
            !material_.Set(factors_, 1.0f))
        {
            error = "Invalid shadow opacity parameters.";
            return false;
        }
    }
    if (!viewProj_ || !world_)
    {
        error = "Invalid shadow caster matrix parameters.";
        return false;
    }
    program_ = std::move(program);
    return true;
}

bool ShadowDepthProgram::Set(const Matrix4f& vp, const Matrix4f& world, Texture* texture,
    float cutoff, float opacityScale, bool opacityRed)
{
    if (!program_ || !view_.Set(viewProj_, vp) || !object_.Set(world_, world))
        return false;
    if (!opacity_)
        return cutoff <= 0;
    if (redCoverage_)
    {
        const auto address = opacityRed ? TextureAddress::Clamp : TextureAddress::Wrap;
        const SamplerDesc samp{TextureFilter::Linear, address, address, address, static_cast<uint8>(opacityRed ? 8 : 4)};
        if (!material_.Set(redCoverage_, opacityRed ? 1.0f : 0.0f) || !material_.SetSampler(sampler_, &samp))
            return false;
    }
    else if (opacityRed) return false;
    return texture && material_.SetTexture(opacity_, texture) && material_.Set(cutoff_, cutoff) &&
        material_.Set(baseColor_, Vector4f(1, 1, 1, opacityScale));
}

bool ShadowDepthProgram::Draw(const RenderOperator& op, const Matrix4f& vp, const Matrix4f& world,
    Texture* texture, float cutoff, float opacityScale, bool opacityRed)
{
    return Set(vp, world, texture, cutoff, opacityScale, opacityRed) && program_->Draw(op, view_, material_, object_);
}

bool ShadowDepthProgram::DrawIndirect(const IndirectDrawDesc& op, const Matrix4f& vp,
    Texture* texture, float cutoff, float opacityScale)
{
    return Set(vp, Matrix4f::IDENTITY, texture, cutoff, opacityScale) &&
        program_->DrawIndirect(op, view_, material_, object_);
}

namespace
{
// Crop orthographic projections to the occupied footprint. The actual box clip
// is still evaluated per receiver. This preserves detail on small subjects
// illuminated by a broad beam without reducing the reach of the light.
Matrix4f LocalProjection(const AnalyticLight& light, unsigned size, const std::vector<ShadowCasterDraw>& casters)
{
    const auto& z = light.directionToLight;
    auto up = z.Cross(light.right);
    if (up.LengthSQ() < 1e-8f)
        up = std::abs(z.z) < 0.99f ? Vector3f::UNIT_Z : Vector3f::UNIT_Y;
    const auto view = Matrix4f::LookAtRH(light.position, light.position - z, up);
    const auto project = [&](const Matrix4f& projection) {
        Matrix4f vp;
        MatrixMultiply(vp, view, projection);
        return vp;
    };
    if (light.type == LightType::Spot)
    {
        const float fov = 2.0f * std::acos(std::clamp(light.outerCos, 0.001f, 0.999999f));
        return project(Matrix4f::PerspectiveFovRH(fov, 1.0f, (std::min)(0.05f, light.range * 0.1f), light.range));
    }
    const auto full = project(Matrix4f::OrthoRH(light.boxWidth, light.boxHeight, 0.0f, light.range));
    AABB occupied;
    for (const auto& draw : casters)
    {
        if (!(draw.shadowMask & light.shadowMask)) continue;
        const auto& b = draw.worldBounds;
        if (b.vMin.x > b.vMax.x || b.vMin.y > b.vMax.y || b.vMin.z > b.vMax.z) return full;
        std::vector<Vector3f> corners;
        b.GetVertexPos(corners);
        for (const auto& p : corners) occupied.Merge(p * view);
    }
    if (occupied.vMin.x > occupied.vMax.x) return full;
    const auto margin = (occupied.vMax - occupied.vMin) * (3.0f / float(size));
    const float x0 = (std::max)(-0.5f * light.boxWidth, occupied.vMin.x - margin.x);
    const float x1 = (std::min)( 0.5f * light.boxWidth, occupied.vMax.x + margin.x);
    const float y0 = (std::max)(-0.5f * light.boxHeight, occupied.vMin.y - margin.y);
    const float y1 = (std::min)( 0.5f * light.boxHeight, occupied.vMax.y + margin.y);
    if (x1 - x0 < 0.001f || y1 - y0 < 0.001f) return full;
    return project(Matrix4f::OrthoOffCenterRH(x0, x1, y0, y1, 0.0f, light.range));
}
} // namespace

bool LocalShadowAtlas::Render(ViewLights& lights, unsigned size,
    const std::vector<ShadowCasterDraw>& casters, const std::shared_ptr<const ShaderAsset>& standard,
    const std::shared_ptr<const ShaderAsset>& instanced, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("LocalShadowAtlas::Render", ProfileCategory::Shadow);
    if (casters.empty() || !size) return true;
    const auto edge = GRenderDevice->GetCapabilities().maxTexture2DSize;
    size = std::clamp(size, 64u, 2048u);
    // Bound resident memory; only shadow casting lights compete for these tiles.
    const unsigned maxEdge = (std::min)(edge ? edge : 4096u, 6144u);
    const unsigned side = (std::min)(3u, maxEdge / size);
    for (auto& item : lights.candidates)
    {
        if (lights.shadowTiles >= side * side) break;
        if (item.slot < 0 || !item.castsShadow ||
            (item.light.type != LightType::Box && item.light.type != LightType::Spot)) continue;
        if (std::none_of(casters.begin(), casters.end(), [&](const ShadowCasterDraw& draw) {
                return (item.light.shadowMask & draw.shadowMask) && CanCast(draw); })) continue;
        item.shadowTile = static_cast<int>(lights.shadowTiles++);
        item.worldToShadow = LocalProjection(item.light, size, casters);
    }
    if (!lights.shadowTiles) return true;
    lights.tileSize = size;
    lights.shadowColumns = static_cast<unsigned>(std::ceil(std::sqrt(float(lights.shadowTiles))));
    const unsigned columns = lights.shadowColumns;
    const unsigned width = size * columns;
    const unsigned height = size * ((lights.shadowTiles + columns - 1) / columns);
    if (!depth_ || depth_->GetDesc().nWidth != width || depth_->GetDesc().nHeight != height)
        depth_ = GRenderDevice->CreateDepthTarget(width, height, Surface::FMT_D32F);
    if (!depth_)
    {
        error = "Could not allocate local light shadow atlas.";
        return false;
    }
    if (!standard_ && !standard_.Bind(standard, nullptr, error)) return false;
    if (instanced && !instanced_ && !instanced_.Bind(instanced, nullptr, error)) return false;

    RenderPassDesc desc{};
    desc.depthTarget = depth_.get();
    desc.clearDepth = true;
    desc.clearDepthValue = 1.0f;
    desc.viewportWidth = width;
    desc.viewportHeight = height;
    desc.overrideDepthStencil = true;
    desc.depthStencilDesc = DepthStencilDesc{};
    desc.debugName = "LocalShadowAtlas";
    const ScopedRenderPass scope(*GRenderDevice, desc);
    if (!scope || !GRenderDevice->SetRasterizerState({false, CullMode::None, FillMode::Solid, 1, 1000}))
    {
        error = "Could not begin local shadow atlas pass.";
        return false;
    }
    for (const auto& item : lights.candidates)
    {
        if (item.shadowTile < 0) continue;
        const unsigned tile = static_cast<unsigned>(item.shadowTile);
        GRenderDevice->SetViewport(int(tile % columns * size), int(tile / columns * size), size, size);
        for (const auto& draw : casters)
        {
            if (!(draw.shadowMask & item.light.shadowMask) || !CanCast(draw)) continue;
            auto& program = draw.cutout ? *draw.cutout : (draw.draw.InstanceBuffer ? instanced_ : standard_);
            if (!program.Draw(draw.draw, item.worldToShadow, draw.world, draw.opacity,
                    draw.cutoff, draw.opacityScale, draw.opacityRed))
            {
                error = "Could not draw local shadow caster.";
                return false;
            }
        }
    }
    lights.localAtlas = depth_.get();
    return true;
}

struct DirectionalShadowPass::Resources
{
    uint64 deviceGeneration = 0;
    std::shared_ptr<const ShaderAsset> asset, instancedAsset;
    std::unique_ptr<RenderTarget> depth;
    unsigned tileCount = 0;
    ShadowDepthProgram standard, instanced;
};

DirectionalShadowPass::DirectionalShadowPass()
    : mapSize_(static_cast<unsigned>(GetDirectionalShadowCVars().mapSize.Get())),
      rasterizer_{false, CullMode::None, FillMode::Solid, GetDirectionalShadowCVars().depthBias.Get(),
          static_cast<int>(std::round(double(GetDirectionalShadowCVars().slopeBias.Get()) * 1000.0))}
{
}
DirectionalShadowPass::DirectionalShadowPass(unsigned mapSizeOverride)
    : mapSize_(mapSizeOverride > 0 ? std::clamp(mapSizeOverride, 64u, 4096u)
                                   : static_cast<unsigned>(GetDirectionalShadowCVars().mapSize.Get())),
      rasterizer_{false, CullMode::None, FillMode::Solid, GetDirectionalShadowCVars().depthBias.Get(),
          static_cast<int>(std::round(double(GetDirectionalShadowCVars().slopeBias.Get()) * 1000.0))}
{
}
DirectionalShadowPass::~DirectionalShadowPass() = default;

void DirectionalShadowPass::Reset()
{
    resources_.reset();
}

DirectionalShadowFrame DirectionalShadowPass::Render(
    const std::shared_ptr<const ShaderAsset>& casterShader, const AABB& sceneBounds,
    const Vector3f& directionToLight, const ShadowCasterDraw* casters, size_t count,
    std::string& error, bool snapToTexels,
    const std::shared_ptr<const ShaderAsset>& instancedCasterShader,
    const std::function<bool(const Matrix4f& lightWorldToClip)>& extraCasters,
    const std::function<bool(const Matrix4f& lightWorldToClip)>& preRenderCompute,
    const ShadowCascadeSet* cascades)
{
    GA_PROFILE_SCOPE_CAT("DirectionalShadowPass::Render", ProfileCategory::Shadow);
    error.clear();
    DirectionalShadowFrame frame;
    const bool hasRegularCasters = casters && count > 0;
    if (!hasRegularCasters && !extraCasters)
        return {};
    const unsigned singleSize = GetMapSize();
    if (cascades)
    {
        if ((cascades->count != 2 && cascades->count != 4) || !cascades->tileSize ||
            cascades->tileSize > ShadowMaxSize() / 2u)
        {
            error = "Invalid shadow cascade layout.";
            return {};
        }
        frame.cascades = *cascades;
        frame.worldToClip = cascades->levels[0].worldToClip;
        frame.texelWorldSize = cascades->levels[0].texelWorldSize;
    }
    else if (!FitDirectionalShadow(sceneBounds, directionToLight, singleSize,
            frame.worldToClip, snapToTexels, &frame.texelWorldSize))
        return {};
    const auto& cvars = GetDirectionalShadowCVars();
    frame.normalBias = cvars.normalBias.Get();
    frame.depthBias = cvars.receiverDepthBias.Get();

    const ShadowCasterDraw* end = hasRegularCasters ? (casters + count) : nullptr;
    const ShadowCasterDraw* first = hasRegularCasters ? std::find_if(casters, end, CanCast) : nullptr;
    if (first == end && !extraCasters)
        return {};

    const uint64 generation = GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0;
    if (!GRenderDevice || generation == 0 || !casterShader || casterShader->pass != ShadowCasterPass)
    {
        error = "The shadow pass requires a render device and a ShadowCaster Shader.";
        return {};
    }

    const unsigned extent = cascades ? 2u * cascades->tileSize : singleSize;
    if (!resources_ || resources_->deviceGeneration != generation || resources_->asset != casterShader ||
        resources_->depth->GetDesc().nWidth != extent)
    {
        auto next = std::make_unique<Resources>();
        next->deviceGeneration = generation;
        next->asset = casterShader;
        next->depth = GRenderDevice->CreateDepthTarget(extent, extent, Surface::FMT_D32F);
        if (!next->depth)
        {
            error = "Could not create the sampled shadow depth target.";
            return {};
        }
        if (!next->standard.Bind(casterShader, nullptr, error))
            return {};
        resources_ = std::move(next);
    }

    auto& data = *resources_;
    if (instancedCasterShader && data.instancedAsset != instancedCasterShader)
    {
        if (!data.instanced.Bind(instancedCasterShader, nullptr, error))
            return {};
        data.instancedAsset = instancedCasterShader;
    }

    constexpr const char* names[] = {"CSM0", "CSM1", "CSM2", "CSM3"};
    const unsigned levels = cascades ? cascades->count : 1u;
    for (unsigned i = 0; i < levels; ++i)
    {
        auto& split = frame.cascades.levels[i];
        const auto& vp = cascades ? split.worldToClip : frame.worldToClip;
        // Compute runs outside render scopes and writes the very next pass's indirect args.
        if (preRenderCompute && !preRenderCompute(vp))
        {
            if (error.empty()) error = "Pre-shadow compute culling failed.";
            return {};
        }

        RenderPassDesc passDesc{};
        passDesc.depthTarget = data.depth.get();
        passDesc.clearDepth = i == 0;
        passDesc.clearDepthValue = 1.0f;
        passDesc.viewportWidth = extent;
        passDesc.viewportHeight = extent;
        passDesc.overrideDepthStencil = true;
        passDesc.depthStencilDesc = DepthStencilDesc{};
        passDesc.debugName = cascades ? names[i] : "DirectionalShadow";

        const ScopedRenderPass depthPass(*GRenderDevice, passDesc);
        if (!depthPass || !GRenderDevice->SetRasterizerState(rasterizer_))
        {
            error = "Could not set the shadow depth pass or rasterizer state.";
            return {};
        }
        if (cascades)
        {
            const auto tile = cascades->tileSize;
            GRenderDevice->SetViewport(int(tile * (i % 2)), int(tile * (i / 2)), tile, tile);
        }
        for (const auto* caster = first; caster != end; ++caster)
        {
            if (!CanCast(*caster) || (cascades && !ShadowCascadeIntersects(split, caster->worldBounds)))
                continue;
            auto& program = caster->cutout ? *caster->cutout :
                (caster->draw.InstanceBuffer ? data.instanced : data.standard);
            if (!program.Draw(caster->draw, vp, caster->world, caster->opacity,
                    caster->cutoff, caster->opacityScale, caster->opacityRed))
            {
                error = "Could not submit a shadow caster draw.";
                return {};
            }
            ++split.submitted;
        }
        if (extraCasters && !extraCasters(vp))
        {
            if (error.empty()) error = "Could not submit extra shadow casters.";
            return {};
        }
    }
    data.tileCount = frame.cascades.count;
    frame.depth = data.depth.get();
    return frame;
}

bool DirectionalShadowPass::ExportTile(unsigned index, std::vector<std::uint8_t>& rgba,
    uint32& width, uint32& height, float& minDepth, float& maxDepth, std::string& error) const
{
    if (!resources_ || !resources_->depth || index >= resources_->tileCount || !GRenderDevice ||
        resources_->deviceGeneration != GRenderDevice->GetDeviceGeneration())
    {
        error = "No live depth texture for this cascade.";
        return false;
    }
    const auto extent = resources_->depth->GetDesc().nWidth;
    const auto side = extent / 2u;
    std::vector<float> pixels(size_t(extent) * extent);
    if (!GRenderDevice->ReadTexture2D(*resources_->depth, pixels.data(), pixels.size() * sizeof(float)))
    {
        error = "Could not read the cascade depth atlas.";
        return false;
    }
    const auto depth = [&](unsigned x, unsigned y) {
        const auto d = pixels[size_t(index / 2 * side + y) * extent + index % 2 * side + x];
        return std::isfinite(d) ? std::clamp(d, 0.0f, 1.0f) : 1.0f;
    };
    width = height = side;
    minDepth = 1;
    maxDepth = 0;
    for (unsigned y = 0; y < side; ++y)
        for (unsigned x = 0; x < side; ++x)
        {
            const auto d = depth(x, y);
            minDepth = (std::min)(minDepth, d);
            maxDepth = (std::max)(maxDepth, d);
        }
    rgba.resize(size_t(side) * side * 4);
    const float span = (std::max)(1e-6f, maxDepth - minDepth);
    for (unsigned y = 0; y < side; ++y)
        for (unsigned x = 0; x < side; ++x)
        {
            const auto d = depth(x, y);
            const auto gray = d >= 1.0f ? 0 : std::lround(255.0f * std::sqrt(1.0f - (d - minDepth) / span));
            auto* p = rgba.data() + (size_t(y) * side + x) * 4;
            p[0] = p[1] = p[2] = static_cast<std::uint8_t>(gray);
            p[3] = 255;
        }
    return true;
}

void DirectionalShadowReceiver::Find(const ShaderProgram& program)
{
    cascadeCount_ = program.Find(ShaderScope::View, "ShadowCascadeCount");
    viewDepth_ = program.Find(ShaderScope::View, "ShadowViewDepth");
    splits_ = program.Find(ShaderScope::View, "ShadowSplits");
    blends_ = program.Find(ShaderScope::View, "ShadowBlendStarts");
    sizes_ = program.Find(ShaderScope::View, "ShadowTexelSizes");
    biases_ = program.Find(ShaderScope::View, "ShadowReceiverBias");
    debugMode_ = program.Find(ShaderScope::View, "ShadowDebugMode");
    pcfSamples_ = program.Find(ShaderScope::View, "ShadowPcfSamples");
    matrices_[0] = program.Find(ShaderScope::View, "ShadowWorldToClip1");
    matrices_[1] = program.Find(ShaderScope::View, "ShadowWorldToClip2");
    matrices_[2] = program.Find(ShaderScope::View, "ShadowWorldToClip3");
    enabled_ = program.Find(ShaderScope::View, "ShadowEnabled");
    worldToClip_ = program.Find(ShaderScope::View, "ShadowWorldToClip");
    texelWorldSize_ = program.Find(ShaderScope::View, "ShadowTexelWorldSize");
    normalBias_ = program.Find(ShaderScope::View, "ShadowNormalBias");
    depthBias_ = program.Find(ShaderScope::View, "ShadowDepthBias");
    texture_ = program.FindShaderResource(ShaderValueType::Texture2D, "DirectionalShadowMap");
}

bool DirectionalShadowReceiver::Apply(ShaderProgram::Parameters& view,
    ShaderProgram::Parameters& material, const DirectionalShadowFrame& frame) const
{
    if (!*this)
        return true;
    bool ok = view.Set(enabled_, frame ? 1.0f : 0.0f) &&
        view.Set(worldToClip_, frame.worldToClip) &&
        material.SetTexture(texture_, frame.depth);
    const auto& set = frame.cascades;
    if (cascadeCount_) ok &= view.Set(cascadeCount_, float(set.count));
    if (pcfSamples_) ok &= view.Set(pcfSamples_, float(ShadowPcfSamples(set.count)));
    if (debugMode_) ok &= view.Set(debugMode_, set.count ? float(set.debugMode) : 0.0f);
    if (set.count)
    {
        if (!cascadeCount_) return false;
        const auto& levels = set.levels;
        for (unsigned i = 1; i < set.count; ++i)
            ok &= view.Set(matrices_[i - 1], levels[i].worldToClip);
        const auto pack = [&](float ShadowCascade::* field) {
            return Vector4f(levels[0].*field, levels[1].*field, levels[2].*field, levels[3].*field);
        };
        auto bias = [&](const ShadowCascade& c) {
            // Legacy 0.00025 maps to half a texel in world space, independent of light-space depth.
            return c.depthSpan > 0.0f ? frame.depthBias * 2000.0f * c.texelWorldSize / c.depthSpan : 0.0f;
        };
        ok &= view.Set(viewDepth_, set.viewDepth);
        ok &= view.Set(splits_, pack(&ShadowCascade::end));
        ok &= view.Set(blends_, pack(&ShadowCascade::blendStart));
        ok &= view.Set(sizes_, pack(&ShadowCascade::texelWorldSize));
        ok &= view.Set(biases_, Vector4f(bias(levels[0]), bias(levels[1]), bias(levels[2]), bias(levels[3])));
    }
    if (texelWorldSize_) ok &= view.Set(texelWorldSize_, frame ? frame.texelWorldSize : 0.0f);
    if (normalBias_) ok &= view.Set(normalBias_, frame ? frame.normalBias : 0.0f);
    if (depthBias_) ok &= view.Set(depthBias_, frame ? frame.depthBias : 0.00025f);
    return ok;
}

} // namespace Aurora
