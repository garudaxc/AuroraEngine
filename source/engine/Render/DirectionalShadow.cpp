#include "Core/stdheader.h"
#include "Core/CmdSystem.h"
#include "Core/Profiler.h"
#include "Render/DirectionalShadow.h"
#include "Render/Renderer.h"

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
        const auto sampler = program->FindShaderResource(ShaderValueType::Sampler, "BaseSampler");
        constexpr SamplerDesc wrap{TextureFilter::Linear, TextureAddress::Wrap,
            TextureAddress::Wrap, TextureAddress::Wrap, 4};
        if (!cutoff_ || !factors_ || !baseColor_ || !material_.SetSampler(sampler, &wrap) ||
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
    float cutoff, float opacityScale)
{
    if (!program_ || !view_.Set(viewProj_, vp) || !object_.Set(world_, world))
        return false;
    if (!opacity_)
        return cutoff <= 0;
    return texture && material_.SetTexture(opacity_, texture) && material_.Set(cutoff_, cutoff) &&
        material_.Set(baseColor_, Vector4f(1, 1, 1, opacityScale));
}

bool ShadowDepthProgram::Draw(const RenderOperator& op, const Matrix4f& vp, const Matrix4f& world,
    Texture* texture, float cutoff, float opacityScale)
{
    return Set(vp, world, texture, cutoff, opacityScale) && program_->Draw(op, view_, material_, object_);
}

bool ShadowDepthProgram::DrawIndirect(const IndirectDrawDesc& op, const Matrix4f& vp,
    Texture* texture, float cutoff, float opacityScale)
{
    return Set(vp, Matrix4f::IDENTITY, texture, cutoff, opacityScale) &&
        program_->DrawIndirect(op, view_, material_, object_);
}

struct DirectionalShadowPass::Resources
{
    uint64 deviceGeneration = 0;
    std::shared_ptr<const ShaderAsset> asset, instancedAsset;
    std::unique_ptr<RenderTarget> depth;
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
    const std::function<bool(const Matrix4f& lightWorldToClip)>& preRenderCompute)
{
    GA_PROFILE_SCOPE_CAT("DirectionalShadowPass::Render", ProfileCategory::Shadow);
    error.clear();
    DirectionalShadowFrame frame;
    const bool hasRegularCasters = casters && count > 0;
    if ((!hasRegularCasters && !extraCasters) || !FitDirectionalShadow(sceneBounds, directionToLight, mapSize_,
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

    if (!resources_ || resources_->deviceGeneration != generation || resources_->asset != casterShader)
    {
        auto next = std::make_unique<Resources>();
        next->deviceGeneration = generation;
        next->asset = casterShader;
        next->depth = GRenderDevice->CreateDepthTarget(mapSize_, mapSize_, Surface::FMT_D32F);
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

    if (preRenderCompute && !preRenderCompute(frame.worldToClip))
    {
        if (error.empty())
            error = "Pre-shadow compute culling failed.";
        return {};
    }

    {
        RenderPassDesc passDesc{};
        passDesc.depthTarget = data.depth.get();
        passDesc.clearDepth = true;
        passDesc.clearDepthValue = 1.0f;
        passDesc.viewportWidth = mapSize_;
        passDesc.viewportHeight = mapSize_;
        passDesc.overrideDepthStencil = true;
        passDesc.depthStencilDesc = DepthStencilDesc{};
        passDesc.debugName = "DirectionalShadow";

        const ScopedRenderPass depthPass(*GRenderDevice, passDesc);
        if (!depthPass || !GRenderDevice->SetRasterizerState(rasterizer_))
        {
            error = "Could not set the shadow depth pass or rasterizer state.";
            return {};
        }
        for (const auto* caster = first; caster != end; ++caster)
        {
            if (!CanCast(*caster))
                continue;
            auto& program = caster->cutout ? *caster->cutout :
                (caster->draw.InstanceBuffer ? data.instanced : data.standard);
            if (!program.Draw(caster->draw, frame.worldToClip, caster->world, caster->opacity,
                    caster->cutoff, caster->opacityScale))
            {
                error = "Could not submit a shadow caster draw.";
                return {};
            }
        }
        if (extraCasters && !extraCasters(frame.worldToClip))
        {
            if (error.empty())
                error = "Could not submit extra shadow casters.";
            return {};
        }
    }
    frame.depth = data.depth.get();
    return frame;
}

void DirectionalShadowReceiver::Find(const ShaderProgram& program)
{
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
    if (texelWorldSize_) ok &= view.Set(texelWorldSize_, frame ? frame.texelWorldSize : 0.0f);
    if (normalBias_) ok &= view.Set(normalBias_, frame ? frame.normalBias : 0.0f);
    if (depthBias_) ok &= view.Set(depthBias_, frame ? frame.depthBias : 0.00025f);
    return ok;
}

} // namespace Aurora
