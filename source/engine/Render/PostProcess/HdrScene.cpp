#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/PostProcess/HdrScene.h"
#include "Render/Common/FullscreenDraw.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Render/Environment/PhysicalSky.h"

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
    std::unique_ptr<RenderTarget> target, depth, resolved;
    RenderTarget* imageDepth = nullptr;
    FullscreenProgram sky, tonemap, resolve;
    std::string resolveError;
    ShaderProgram::Parameter grade, bypassAces, resolveCoverage, lift, gain;
    ShaderProgram::Parameter sourceOutputSize, depthProjection, focusRanges, blurRadius, sourceColor, sourceDepth;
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
    next->lift = next->tonemap.program.Find(ShaderScope::View, "GradeLift");
    next->gain = next->tonemap.program.Find(ShaderScope::View, "GradeGainDelta");
    next->grade = next->tonemap.program.Find(ShaderScope::View, "GradeParams");
    next->bypassAces = next->tonemap.program.Find(ShaderScope::View, "BypassAces");
    next->resolveCoverage = next->tonemap.program.Find(ShaderScope::View, "ResolveCoverage");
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
    // Existing applications may load older shader packs. Only require the new
    // program on views requesting depth of field or supersampling.
    auto& resolve = next->resolve;
    if (!assets.Contains(ImageResolveShaderId))
        next->resolveError = "The shader pack does not contain image-resolve.";
    else if (resolve.Create(assets, ImageResolveShaderId, next->triangle, next->resolveError))
    {
        next->sourceOutputSize = resolve.program.Find(ShaderScope::View, "SourceOutputSize");
        next->depthProjection = resolve.program.Find(ShaderScope::View, "DepthProjection");
        next->focusRanges = resolve.program.Find(ShaderScope::View, "FocusRanges");
        next->blurRadius = resolve.program.Find(ShaderScope::View, "BlurRadius");
        next->sourceColor = resolve.program.FindShaderResource(ShaderValueType::Texture2D, "SceneColor");
        next->sourceDepth = resolve.program.FindShaderResource(ShaderValueType::Texture2D, "SceneDepth");
        const auto sceneSampler = resolve.program.FindShaderResource(ShaderValueType::Sampler, "SceneSampler");
        if (!next->sourceOutputSize || !next->depthProjection || !next->focusRanges || !next->blurRadius ||
            !next->sourceColor || !next->sourceDepth || !resolve.material.SetSampler(sceneSampler, &linearClamp))
            next->resolveError = "Invalid image-resolve shader parameters.";
    }
    else if (next->resolveError.empty())
        next->resolveError = "Could not create image-resolve.";
    resources_ = std::move(next);
    return true;
}

RenderTarget* HdrScene::ImageDepth() const
{
    return resources_ ? resources_->imageDepth : nullptr;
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
    const std::function<void()>& drawOpaque, std::string& error, RenderTarget* externalDepth, PhysicalSky* sky,
    const ImageSettings& settings, const Matrix4f& projection, const HdrOpaqueExtension* extension,
    const Composite& composite, bool fractionalCoverage)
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
    data.imageDepth = nullptr;
    const auto activeViewport = ResolveActiveViewport(outputState, width, height);
    const auto image = visualization == RenderVisualizationMode::Lit ? settings.Sanitized() : ImageSettings{};
    const bool needDepth = image.NeedsDepth() || extension || composite;
    if (needDepth && (activeViewport.width != width || activeViewport.height != height || !drawOpaque))
    {
        error = "Image depth and supersampling require a full HDR view with a scene draw.";
        return false;
    }
    if (extension && (!extension->prepare || !extension->draw ||
            (externalDepth && externalDepth->GetDesc().nFormat != Surface::FMT_D32F)))
    {
        error = "The HDR opaque extension requires both callbacks and a D32F depth target.";
        return false;
    }
    if (image.Resolve() && !data.resolveError.empty())
    {
        error = data.resolveError;
        return false;
    }
    if ((image.ColorBalance() && (!data.lift || !data.gain)) ||
        (image.Grade() && (!data.grade || !data.bypassAces)) ||
        ((image.Resolve() || fractionalCoverage) && !data.resolveCoverage))
    {
        error = "The tonemap shader must be updated to support image settings.";
        return false;
    }
    const unsigned sceneWidth = image.Scaled(width), sceneHeight = image.Scaled(height);
    const auto ensure = [](std::unique_ptr<RenderTarget>& target, unsigned w, unsigned h, bool depth) {
        if (target && target->GetDesc().nWidth == w && target->GetDesc().nHeight == h)
            return true;
        auto next = depth ? GRenderDevice->CreateDepthTarget(w, h, Surface::FMT_D32F)
                          : GRenderDevice->CreateColorTarget(w, h, Surface::FMT_A16B16G16R16F);
        if (!next) return false;
        target = std::move(next);
        return true;
    };
    const bool ownDepth = needDepth && !externalDepth;
    if (!ensure(data.target, sceneWidth, sceneHeight, false) ||
        (ownDepth && !ensure(data.depth, sceneWidth, sceneHeight, true)) ||
        (image.Resolve() && !ensure(data.resolved, width, height, false)))
    {
        error = "Could not allocate HDR scene color, depth or resolve targets.";
        return false;
    }
    if (ownDepth) externalDepth = data.depth.get();
    const auto sceneViewport = [&](RenderPassDesc& pass) {
        if (image.renderScale > 1.0f)
        {
            pass.viewportWidth = sceneWidth;
            pass.viewportHeight = sceneHeight;
        }
    };

    const Color clearZero(0.0f, 0.0f, 0.0f, 0.0f);
    bool targetCleared = false;
    const Matrix4f* effectiveClipToSky = VisualizationUsesSky(visualization) ? clipToSky : nullptr;

    if (effectiveClipToSky)
    {
        GA_PROFILE_SCOPE_CAT("HdrScene::Sky", ProfileCategory::Render);
        RenderPassDesc skyPass{};
        skyPass.colorTarget = data.target.get();
        sceneViewport(skyPass);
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
                depthDesc.nWidth != sceneWidth || depthDesc.nHeight != sceneHeight)
            {
                error = "The HDR scene external depth target must be a depth-stencil surface matching the scene size.";
                return false;
            }
        }
        RenderPassDesc opaquePass{};
        opaquePass.colorTarget = data.target.get();
        sceneViewport(opaquePass);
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
        opaquePass.clearDepth = ownDepth;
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

    if (extension)
    {
        // The opaque pass is closed here. Only the outer logical output
        // (e.g. FXAA) may remain on the stack while taking the snapshot.
        if (!extension->prepare(data.target.get(), externalDepth, error)) return false;
        RenderPassDesc resume{};
        resume.colorTarget = data.target.get();
        resume.depthTarget = externalDepth;
        sceneViewport(resume);
        resume.debugName = "HdrAfterOpaque";
        const ScopedRenderPass pass(*GRenderDevice, resume);
        if (!pass)
        {
            error = "Could not resume HDR rendering after the opaque snapshot.";
            return false;
        }
        if (!extension->draw(error)) return false;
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

    RenderTarget* linearScene = data.target.get();
    if (needDepth) data.imageDepth = externalDepth;
    if (composite && !composite(*linearScene, *externalDepth, error)) return false;
    if (image.Resolve())
    {
        GA_PROFILE_SCOPE_CAT("HdrScene::ImageResolve", ProfileCategory::PostProcess);
        RenderPassDesc desc{};
        desc.colorTarget = data.resolved.get();
        desc.resetBlendState = true;
        desc.debugName = "ImageResolve";
        const ScopedRenderPass pass(*GRenderDevice, desc);
        if (!pass)
        {
            error = "Could not begin the HDR image resolve pass.";
            return false;
        }
        auto& resolve = data.resolve;
        const bool drawn = resolve.view.Set(data.sourceOutputSize,
                Vector4f(float(sceneWidth), float(sceneHeight), float(width), float(height))) &&
            resolve.view.Set(data.depthProjection,
                Vector4f(projection._33, projection._34, projection._43, projection._44)) &&
            resolve.view.Set(data.focusRanges,
                Vector4f(image.nearBlurStart, image.nearBlurEnd, image.farBlurStart, image.farBlurEnd)) &&
            resolve.view.Set(data.blurRadius, image.blurRadius) &&
            resolve.material.SetTexture(data.sourceColor, data.target.get()) &&
            resolve.material.SetTexture(data.sourceDepth, externalDepth) && resolve.Draw(data.triangle);
        resolve.material.SetTexture(data.sourceColor, nullptr);
        resolve.material.SetTexture(data.sourceDepth, nullptr);
        if (!drawn)
        {
            error = "Could not resolve the HDR scene.";
            return false;
        }
        linearScene = data.resolved.get();
    }
    BloomSettings cleanBloom = bloom.Sanitized();
    if (!VisualizationUsesBloom(visualization))
        cleanBloom.enabled = false;
    RenderTarget* bloomTarget = nullptr;
    if (cleanBloom.IsActive())
    {
        bloomTarget = data.bloom.Execute(*linearScene, activeViewport, exposureEv, cleanBloom, error);
        if (!bloomTarget)
            return false;
    }

    // A soft sprite over the clear target has fractional alpha even at native resolution.
    // Use the existing premultiplied resolve to avoid clipping it at the opaque alpha threshold.
    const bool coverage = (image.Resolve() || fractionalCoverage) && effectiveClipToSky == nullptr;
    const bool blendHalo = coverage || (bloomTarget != nullptr && effectiveClipToSky == nullptr);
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
    if (data.lift) data.tonemap.view.Set(data.lift, Vector3f(image.lift[0], image.lift[1], image.lift[2]));
    if (data.gain) data.tonemap.view.Set(data.gain,
        Vector3f(image.gain[0] - 1.0f, image.gain[1] - 1.0f, image.gain[2] - 1.0f));
    if (data.grade)
        data.tonemap.view.Set(data.grade, Vector4f(image.contrast * 0.01f, image.saturation * 0.01f,
            image.vignette, image.vignetteSmoothness));
    if (data.bypassAces) data.tonemap.view.Set(data.bypassAces, image.aces ? 0.0f : 1.0f);
    if (data.resolveCoverage) data.tonemap.view.Set(data.resolveCoverage, coverage ? 1.0f : 0.0f);
    data.tonemap.material.SetTexture(data.sceneColor, linearScene);
    data.tonemap.material.SetTexture(data.bloomColor, bloomTarget);
    const bool drawn = data.tonemap.Draw(data.triangle);
    data.tonemap.material.SetTexture(data.sceneColor, nullptr);
    data.tonemap.material.SetTexture(data.bloomColor, nullptr);
    if (!drawn)
        error = "Could not draw the tonemap pass.";
    return drawn;
}

} // namespace Aurora
