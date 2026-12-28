#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/HdrScene.h"
#include "Render/FullscreenDraw.h"
#include "Render/StudioEnvironment.h"
#include "Render/PhysicalSky.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{

BloomPass::Viewport ResolveActiveViewport(const RenderOutputStateSnapshot& outputState, unsigned width, unsigned height)
{
    const float rawW = outputState.viewport[2];
    const float rawH = outputState.viewport[3];
    if (std::isfinite(outputState.viewport[0]) && std::isfinite(outputState.viewport[1]) &&
        std::isfinite(rawW) && std::isfinite(rawH) && rawW > 0.0f && rawH > 0.0f)
    {
        const long x0 = (std::max)(0L, std::lround(outputState.viewport[0]));
        const long y0 = (std::max)(0L, std::lround(outputState.viewport[1]));
        const long x1 = (std::min)(static_cast<long>(width), std::lround(outputState.viewport[0] + rawW));
        const long y1 = (std::min)(static_cast<long>(height), std::lround(outputState.viewport[1] + rawH));
        if (x1 > x0 && y1 > y0)
        {
            return {
                static_cast<unsigned>(x0),
                static_cast<unsigned>(y0),
                static_cast<unsigned>(x1 - x0),
                static_cast<unsigned>(y1 - y0),
            };
        }
    }
    return {0u, 0u, width, height};
}

} // namespace

struct HdrScene::Resources
{
    uint64 deviceGeneration = 0;
    FullscreenTriangle triangle;
    std::unique_ptr<RenderTarget> target;
    FullscreenProgram sky, tonemap;
    BloomPass bloom;
    ShaderProgram::Parameter clipToSky, exposure, bloomIntensity, viewportPixels, bloomTint, displayOutputMode,
        sceneColor, bloomColor;
};

HdrScene::HdrScene() = default;
HdrScene::~HdrScene() = default;

bool HdrScene::Create(IShaderAssetLibrary& assets, Texture& skyCube, std::string& error)
{
    return Create(assets, &skyCube, error);
}

bool HdrScene::Create(IShaderAssetLibrary& assets, Texture* skyCube, std::string& error)
{
    error.clear();
    const uint64 generation = GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0;
    if (!GRenderDevice || generation == 0)
    {
        error = "The HDR scene pass requires a render device.";
        return false;
    }

    auto next = std::make_unique<Resources>();
    next->deviceGeneration = generation;
    if (!next->triangle.Create(error) || !next->sky.Create(assets, SkyShaderId, next->triangle, error) ||
        !next->tonemap.Create(assets, TonemapShaderId, next->triangle, error) ||
        !next->bloom.Create(assets, error))
        return false;

    constexpr SamplerDesc linearClamp{TextureFilter::Linear, TextureAddress::Clamp,
        TextureAddress::Clamp, TextureAddress::Clamp};

    next->clipToSky = next->sky.program.Find(ShaderScope::View, "ClipToSky");
    const auto radiance = next->sky.program.FindShaderResource(ShaderValueType::TextureCube, "EnvironmentRadiance");
    const auto sampler = next->sky.program.FindShaderResource(ShaderValueType::Sampler, "EnvironmentSampler");
    next->exposure = next->tonemap.program.Find(ShaderScope::View, "ExposureEV");
    next->bloomIntensity = next->tonemap.program.Find(ShaderScope::View, "BloomIntensity");
    next->viewportPixels = next->tonemap.program.Find(ShaderScope::View, "ViewportPixels");
    next->bloomTint = next->tonemap.program.Find(ShaderScope::View, "BloomTint");
    next->displayOutputMode = next->tonemap.program.Find(ShaderScope::View, "DisplayOutputMode");
    next->sceneColor = next->tonemap.program.FindShaderResource(ShaderValueType::Texture2D, "SceneColor");
    next->bloomColor = next->tonemap.program.FindShaderResource(ShaderValueType::Texture2D, "BloomColor");
    const auto bloomSampler = next->tonemap.program.FindShaderResource(ShaderValueType::Sampler, "BloomSampler");
    if (!next->sky.view.Set(next->clipToSky, Matrix4f::IDENTITY) ||
        !next->sky.material.SetTexture(radiance, skyCube) ||
        !next->sky.material.SetSampler(sampler, &StudioEnvironment::Sampler) ||
        !next->tonemap.view.Set(next->exposure, 0.0f) ||
        !next->tonemap.view.Set(next->bloomIntensity, 0.0f) ||
        !next->tonemap.view.Set(next->viewportPixels, Vector4f(0, 0, 1, 1)) ||
        !next->tonemap.view.Set(next->bloomTint, Vector3f(1, 1, 1)) ||
        (next->displayOutputMode && !next->tonemap.view.Set(next->displayOutputMode, 0.0f)) ||
        !next->tonemap.material.SetTexture(next->sceneColor, nullptr) ||
        !next->tonemap.material.SetTexture(next->bloomColor, nullptr) ||
        !next->tonemap.material.SetSampler(bloomSampler, &linearClamp))
    {
        error = "Invalid sky or tonemap Shader parameters.";
        return false;
    }
    resources_ = std::move(next);
    return true;
}

void HdrScene::Reset()
{
    resources_.reset();
}

bool HdrScene::Draw(unsigned width, unsigned height, const Matrix4f* clipToSky, float exposureEv,
    const std::function<void()>& drawOpaque, std::string& error)
{
    BloomSettings disabled{};
    disabled.enabled = false;
    return Draw(width, height, clipToSky, exposureEv, disabled, drawOpaque, error);
}

bool HdrScene::Draw(unsigned width, unsigned height, const Matrix4f* clipToSky, float exposureEv,
    const BloomSettings& bloom, const std::function<void()>& drawOpaque, std::string& error)
{
    return Draw(width, height, clipToSky, exposureEv, bloom, RenderVisualizationMode::Lit, drawOpaque, error);
}

bool HdrScene::Draw(unsigned width, unsigned height, const Matrix4f* clipToSky, float exposureEv,
    const BloomSettings& bloom, RenderVisualizationMode visualization,
    const std::function<void()>& drawOpaque, std::string& error, RenderTarget* externalDepth, PhysicalSky* sky)
{
    GA_PROFILE_SCOPE_CAT("HdrScene::Draw", ProfileCategory::Render);
    error.clear();
    if (!resources_ || !GRenderDevice ||
        resources_->deviceGeneration != GRenderDevice->GetDeviceGeneration() || !width || !height)
    {
        error = "Invalid device or size for the HDR scene pass.";
        return false;
    }
    if (!std::isfinite(exposureEv) || exposureEv < -8.0f || exposureEv > 8.0f)
    {
        error = "The HDR scene exposure must be between -8 and 8 EV.";
        return false;
    }
    const auto outputState = GRenderDevice->CaptureOutputState();
    if (outputState.handles[0] == 0)
    {
        error = "The HDR scene pass requires a bound output target.";
        return false;
    }

    auto& data = *resources_;
    if (!data.target || data.target->GetDesc().nWidth != width || data.target->GetDesc().nHeight != height)
    {
        auto target = GRenderDevice->CreateColorTarget(width, height, Surface::FMT_A16B16G16R16F);
        if (!target)
        {
            error = "Could not create the RGBA16F scene target.";
            return false;
        }
        data.target = std::move(target);
    }

    const Color clearZero(0.0f, 0.0f, 0.0f, 0.0f);
    bool targetCleared = false;
    const Matrix4f* effectiveClipToSky = VisualizationUsesSky(visualization) ? clipToSky : nullptr;

    if (effectiveClipToSky)
    {
        GA_PROFILE_SCOPE_CAT("HdrScene::Sky", ProfileCategory::Render);
        RenderPassDesc skyPass{};
        skyPass.colorTarget = data.target.get();
        skyPass.clearColor = true;
        skyPass.clearColorValue = clearZero;
        skyPass.resetBlendState = true;
        skyPass.debugName = "HdrSky";
        const ScopedRenderPass skyScope(*GRenderDevice, skyPass);
        if (!skyScope)
        {
            error = "Could not begin the HDR studio sky pass.";
            return false;
        }
        targetCleared = true;
        data.sky.view.Set(data.clipToSky, *effectiveClipToSky);
        if (sky && sky->Active())
        {
            if (!sky->Draw(*effectiveClipToSky, error)) return false;
        }
        else if (!data.sky.Draw(data.triangle))
        {
            error = "Could not draw the studio sky.";
            return false;
        }
    }

    if (drawOpaque)
    {
        GA_PROFILE_SCOPE_CAT("HdrScene::Opaque", ProfileCategory::Render);
        if (externalDepth)
        {
            const auto& depthDesc = externalDepth->GetDesc();
            if (depthDesc.nUsage != Surface::USAGE_DEPTHSTENCIL ||
                depthDesc.nWidth != width || depthDesc.nHeight != height)
            {
                error = "The HDR scene external depth target must be a depth-stencil surface matching the scene size.";
                return false;
            }
        }
        RenderPassDesc opaquePass{};
        opaquePass.colorTarget = data.target.get();
        if (externalDepth)
        {
            opaquePass.depthTarget = externalDepth;
            opaquePass.useActiveDepth = false;
        }
        else
        {
            opaquePass.useActiveDepth = true;
        }
        opaquePass.clearColor = !targetCleared;
        opaquePass.clearColorValue = clearZero;
        opaquePass.clearDepth = false;
        opaquePass.debugName = "HdrOpaque";
        const ScopedRenderPass opaqueScope(*GRenderDevice, opaquePass);
        if (!opaqueScope)
        {
            error = "Could not begin the HDR opaque pass.";
            return false;
        }
        targetCleared = true;
        drawOpaque();
    }

    if (!targetCleared)
    {
        RenderPassDesc clearPass{};
        clearPass.colorTarget = data.target.get();
        clearPass.clearColor = true;
        clearPass.clearColorValue = clearZero;
        clearPass.debugName = "HdrClear";
        const ScopedRenderPass clearScope(*GRenderDevice, clearPass);
        if (!clearScope)
        {
            error = "Could not clear the HDR scene target.";
            return false;
        }
    }

    const BloomPass::Viewport activeViewport = ResolveActiveViewport(outputState, width, height);
    BloomSettings cleanBloom = bloom.Sanitized();
    if (!VisualizationUsesBloom(visualization))
        cleanBloom.enabled = false;
    RenderTarget* bloomTarget = nullptr;
    if (cleanBloom.IsActive())
    {
        bloomTarget = data.bloom.Execute(*data.target, activeViewport, exposureEv, cleanBloom, error);
        if (!bloomTarget)
            return false;
    }

    const bool blendHalo = bloomTarget != nullptr && effectiveClipToSky == nullptr;
    GA_PROFILE_SCOPE_CAT("HdrScene::Tonemap", ProfileCategory::PostProcess);
    RenderPassDesc tonemapPass{};
    tonemapPass.useActiveColor = true;
    tonemapPass.resetBlendState = !blendHalo;
    tonemapPass.debugName = "ToneMap";
    const ScopedRenderPass tonemapScope(*GRenderDevice, tonemapPass);
    if (!tonemapScope)
    {
        error = "Could not begin the HDR tonemap pass.";
        return false;
    }

    if (blendHalo)
    {
        constexpr BlendDesc haloBlend{
            true,
            BlendFactor::One,
            BlendFactor::InvSrcAlpha,
            BlendOp::Add,
            0x0F,
            false,
        };
        if (!GRenderDevice->SetBlendState(haloBlend))
        {
            error = "Could not set the HDR bloom halo blend state.";
            return false;
        }
    }

    data.tonemap.view.Set(data.exposure, exposureEv);
    data.tonemap.view.Set(data.bloomIntensity, bloomTarget ? cleanBloom.intensity : 0.0f);
    data.tonemap.view.Set(data.viewportPixels, Vector4f(
        static_cast<float>(activeViewport.x),
        static_cast<float>(activeViewport.y),
        static_cast<float>(activeViewport.x + activeViewport.width),
        static_cast<float>(activeViewport.y + activeViewport.height)));
    data.tonemap.view.Set(data.bloomTint, cleanBloom.tint);
    if (data.displayOutputMode)
        data.tonemap.view.Set(data.displayOutputMode, static_cast<float>(GetHdrDisplayMode(visualization)));
    data.tonemap.material.SetTexture(data.sceneColor, data.target.get());
    data.tonemap.material.SetTexture(data.bloomColor, bloomTarget);
    const bool drawn = data.tonemap.Draw(data.triangle);
    data.tonemap.material.SetTexture(data.sceneColor, nullptr);
    data.tonemap.material.SetTexture(data.bloomColor, nullptr);
    if (!drawn)
        error = "Could not draw the tonemap pass.";
    return drawn;
}

} // namespace Aurora
