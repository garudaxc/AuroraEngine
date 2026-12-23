#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/BloomPass.h"
#include "Render/FullscreenDraw.h"
#include "Resource/Texture.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{

float SanitizeFloat(float value, float fallback, float minVal, float maxVal)
{
    return std::isfinite(value) ? std::clamp(value, minVal, maxVal) : fallback;
}

} // namespace

bool BloomSettings::IsActive() const
{
    return enabled && std::isfinite(intensity) && intensity > 0.0f;
}

BloomSettings BloomSettings::Sanitized() const
{
    BloomSettings result = *this;
    result.threshold = SanitizeFloat(threshold, 1.0f, 0.0f, 64.0f);
    result.softKnee = SanitizeFloat(softKnee, 0.5f, 0.0f, 1.0f);
    result.intensity = SanitizeFloat(intensity, 0.25f, 0.0f, 16.0f);
    result.scatter = SanitizeFloat(scatter, 0.68f, 0.05f, 0.95f);
    result.filterRadius = SanitizeFloat(filterRadius, 1.0f, 0.5f, 2.0f);
    result.clampMax = SanitizeFloat(clampMax, 64.0f, 1.0f, 65504.0f);
    result.maxMipCount = std::clamp(maxMipCount, 1u, BloomPass::MaxPyramidMips);
    result.tint.x = SanitizeFloat(tint.x, 1.0f, 0.0f, 16.0f);
    result.tint.y = SanitizeFloat(tint.y, 1.0f, 0.0f, 16.0f);
    result.tint.z = SanitizeFloat(tint.z, 1.0f, 0.0f, 16.0f);
    return result;
}

struct BloomPass::Resources
{
    uint64 deviceGeneration = 0;
    FullscreenTriangle triangle;
    FullscreenProgram prefilter;
    FullscreenProgram downsample;
    FullscreenProgram upsample;

    ShaderProgram::Parameter prefilterViewport;
    ShaderProgram::Parameter prefilterInvSizes;
    ShaderProgram::Parameter prefilterThreshold;
    ShaderProgram::Parameter prefilterExposureClamp;
    ShaderProgram::Parameter prefilterSceneColor;

    ShaderProgram::Parameter downsampleInvSizes;
    ShaderProgram::Parameter downsampleSourceMip;

    ShaderProgram::Parameter upsampleParams;
    ShaderProgram::Parameter upsampleSourceMip;

    std::vector<std::unique_ptr<RenderTarget>> mips;
    unsigned cachedVpW = 0;
    unsigned cachedVpH = 0;
    unsigned cachedMaxMips = 0;
};

std::vector<std::pair<unsigned, unsigned>> BloomPass::ComputeMipSizes(
    unsigned viewportWidth, unsigned viewportHeight, unsigned maxMipCount)
{
    std::vector<std::pair<unsigned, unsigned>> sizes;
    if (viewportWidth == 0 || viewportHeight == 0 || maxMipCount == 0)
        return sizes;

    const unsigned limit = std::clamp(maxMipCount, 1u, MaxPyramidMips);
    unsigned w = (std::max)(1u, viewportWidth / 2u);
    unsigned h = (std::max)(1u, viewportHeight / 2u);
    sizes.emplace_back(w, h);
    while (sizes.size() < limit)
    {
        const unsigned nw = w / 2u;
        const unsigned nh = h / 2u;
        if (nw < 2u || nh < 2u)
            break;
        sizes.emplace_back(nw, nh);
        w = nw;
        h = nh;
    }
    return sizes;
}

BloomPass::BloomPass() = default;
BloomPass::~BloomPass() = default;

bool BloomPass::Create(IShaderAssetLibrary& assets, std::string& error)
{
    error.clear();
    const uint64 generation = GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0;
    if (!generation)
    {
        error = "The bloom pass requires a render device.";
        return false;
    }

    auto next = std::make_unique<Resources>();
    next->deviceGeneration = generation;
    if (!next->triangle.Create(error) ||
        !next->prefilter.Create(assets, PrefilterShaderId, next->triangle, error) ||
        !next->downsample.Create(assets, DownsampleShaderId, next->triangle, error) ||
        !next->upsample.Create(assets, UpsampleShaderId, next->triangle, error))
        return false;

    constexpr SamplerDesc linearClamp{TextureFilter::Linear, TextureAddress::Clamp,
        TextureAddress::Clamp, TextureAddress::Clamp};

    auto& pre = next->prefilter;
    next->prefilterViewport = pre.program.Find(ShaderScope::View, "ViewportPixels");
    next->prefilterInvSizes = pre.program.Find(ShaderScope::View, "TargetAndSourceInvSize");
    next->prefilterThreshold = pre.program.Find(ShaderScope::View, "ThresholdParams");
    next->prefilterExposureClamp = pre.program.Find(ShaderScope::View, "ExposureClamp");
    next->prefilterSceneColor = pre.program.FindShaderResource(ShaderValueType::Texture2D, "SceneColor");
    const auto preSampler = pre.program.FindShaderResource(ShaderValueType::Sampler, "SceneSampler");

    auto& down = next->downsample;
    next->downsampleInvSizes = down.program.Find(ShaderScope::View, "TargetAndSourceInvSize");
    next->downsampleSourceMip = down.program.FindShaderResource(ShaderValueType::Texture2D, "SourceMip");
    const auto downSampler = down.program.FindShaderResource(ShaderValueType::Sampler, "SourceSampler");

    auto& up = next->upsample;
    next->upsampleParams = up.program.Find(ShaderScope::View, "UpsampleParams");
    next->upsampleSourceMip = up.program.FindShaderResource(ShaderValueType::Texture2D, "SourceMip");
    const auto upSampler = up.program.FindShaderResource(ShaderValueType::Sampler, "SourceSampler");

    if (!pre.view.Set(next->prefilterViewport, Vector4f(0, 0, 1, 1)) ||
        !pre.view.Set(next->prefilterInvSizes, Vector4f(1, 1, 1, 1)) ||
        !pre.view.Set(next->prefilterThreshold, Vector4f(1, 0.5f, 1, 0.5f)) ||
        !pre.view.Set(next->prefilterExposureClamp, Vector4f(1, 64, 1, 0)) ||
        !pre.material.SetTexture(next->prefilterSceneColor, nullptr) ||
        !pre.material.SetSampler(preSampler, &linearClamp) ||
        !down.view.Set(next->downsampleInvSizes, Vector4f(1, 1, 1, 1)) ||
        !down.material.SetTexture(next->downsampleSourceMip, nullptr) ||
        !down.material.SetSampler(downSampler, &linearClamp) ||
        !up.view.Set(next->upsampleParams, Vector4f(1, 1, 1, 1)) ||
        !up.material.SetTexture(next->upsampleSourceMip, nullptr) ||
        !up.material.SetSampler(upSampler, &linearClamp))
    {
        error = "Invalid bloom shader parameters.";
        return false;
    }

    resources_ = std::move(next);
    return true;
}

void BloomPass::Reset()
{
    resources_.reset();
}

RenderTarget* BloomPass::Execute(Texture& sceneColor, const Viewport& viewport, float exposureEv,
    const BloomSettings& settings, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("BloomPass::Execute", ProfileCategory::PostProcess);
    error.clear();
    if (!resources_ || !GRenderDevice ||
        resources_->deviceGeneration != GRenderDevice->GetDeviceGeneration())
    {
        error = "Invalid device for the bloom pass.";
        return nullptr;
    }
    if (!std::isfinite(exposureEv) || exposureEv < -8.0f || exposureEv > 8.0f)
    {
        error = "Bloom exposure must be between -8 and 8 EV.";
        return nullptr;
    }

    const auto& srcDesc = sceneColor.GetDesc();
    if (srcDesc.nWidth == 0 || srcDesc.nHeight == 0 ||
        viewport.width == 0 || viewport.height == 0 ||
        viewport.x >= srcDesc.nWidth || viewport.y >= srcDesc.nHeight ||
        viewport.width > srcDesc.nWidth - viewport.x || viewport.height > srcDesc.nHeight - viewport.y)
    {
        error = "Invalid scene texture or viewport for the bloom pass.";
        return nullptr;
    }

    const BloomSettings clean = settings.Sanitized();
    if (!clean.IsActive())
        return nullptr;

    auto& data = *resources_;
    if (data.mips.empty() || data.cachedVpW != viewport.width || data.cachedVpH != viewport.height ||
        data.cachedMaxMips != clean.maxMipCount)
    {
        const auto sizes = ComputeMipSizes(viewport.width, viewport.height, clean.maxMipCount);
        std::vector<std::unique_ptr<RenderTarget>> nextMips;
        nextMips.reserve(sizes.size());
        for (const auto& [mipW, mipH] : sizes)
        {
            auto target = GRenderDevice->CreateColorTarget(mipW, mipH, Surface::FMT_A16B16G16R16F);
            if (!target)
            {
                error = "Could not create the RGBA16F bloom pyramid target.";
                return nullptr;
            }
            nextMips.push_back(std::move(target));
        }
        data.mips = std::move(nextMips);
        data.cachedVpW = viewport.width;
        data.cachedVpH = viewport.height;
        data.cachedMaxMips = clean.maxMipCount;
    }

    auto& device = *GRenderDevice;
    const float srcInvW = 1.0f / static_cast<float>(srcDesc.nWidth);
    const float srcInvH = 1.0f / static_cast<float>(srcDesc.nHeight);

    // 1. Prefilter + initial 2x downsample into mip 0
    {
        GA_PROFILE_SCOPE_CAT("Bloom::Prefilter", ProfileCategory::PostProcess);
        auto* dst = data.mips[0].get();
        const unsigned dstW = dst->GetDesc().nWidth;
        const unsigned dstH = dst->GetDesc().nHeight;
        RenderPassDesc pass{};
        pass.colorTarget = dst;
        pass.viewportWidth = dstW;
        pass.viewportHeight = dstH;
        pass.resetBlendState = true;
        pass.debugName = "BloomPrefilter";
        const ScopedRenderPass scope(device, pass);
        if (!scope)
        {
            error = "Could not begin the bloom prefilter pass.";
            return nullptr;
        }

        const float knee = clean.threshold * clean.softKnee;
        data.prefilter.view.Set(data.prefilterViewport, Vector4f(
            static_cast<float>(viewport.x),
            static_cast<float>(viewport.y),
            static_cast<float>(viewport.x + viewport.width),
            static_cast<float>(viewport.y + viewport.height)));
        data.prefilter.view.Set(data.prefilterInvSizes, Vector4f(
            1.0f / static_cast<float>(dstW),
            1.0f / static_cast<float>(dstH),
            srcInvW,
            srcInvH));
        data.prefilter.view.Set(data.prefilterThreshold, Vector4f(
            clean.threshold,
            clean.threshold - knee,
            2.0f * knee,
            0.25f / (std::max)(knee, 1e-5f)));
        data.prefilter.view.Set(data.prefilterExposureClamp, Vector4f(
            std::exp2(exposureEv),
            clean.clampMax,
            clean.karisAverage ? 1.0f : 0.0f,
            0.0f));
        data.prefilter.material.SetTexture(data.prefilterSceneColor, &sceneColor);
        const bool drawn = data.prefilter.Draw(data.triangle);
        data.prefilter.material.SetTexture(data.prefilterSceneColor, nullptr);
        if (!drawn)
        {
            error = "Could not draw the bloom prefilter pass.";
            return nullptr;
        }
    }

    // 2. Progressive 13-tap downsample chain
    {
        GA_PROFILE_SCOPE_CAT("Bloom::Downsample", ProfileCategory::PostProcess);
        for (size_t i = 1; i < data.mips.size(); ++i)
    {
        auto* src = data.mips[i - 1].get();
        auto* dst = data.mips[i].get();
        const unsigned dstW = dst->GetDesc().nWidth;
        const unsigned dstH = dst->GetDesc().nHeight;
        const unsigned mipSrcW = src->GetDesc().nWidth;
        const unsigned mipSrcH = src->GetDesc().nHeight;

        RenderPassDesc pass{};
        pass.colorTarget = dst;
        pass.viewportWidth = dstW;
        pass.viewportHeight = dstH;
        pass.resetBlendState = true;
        pass.debugName = "BloomDownsample";
        const ScopedRenderPass scope(device, pass);
        if (!scope)
        {
            error = "Could not begin a bloom downsample pass.";
            return nullptr;
        }

        data.downsample.view.Set(data.downsampleInvSizes, Vector4f(
            1.0f / static_cast<float>(dstW),
            1.0f / static_cast<float>(dstH),
            1.0f / static_cast<float>(mipSrcW),
            1.0f / static_cast<float>(mipSrcH)));
        data.downsample.material.SetTexture(data.downsampleSourceMip, src);
        const bool drawn = data.downsample.Draw(data.triangle);
        data.downsample.material.SetTexture(data.downsampleSourceMip, nullptr);
        if (!drawn)
        {
            error = "Could not draw a bloom downsample pass.";
            return nullptr;
        }
    }
    }

    // 3. Progressive 3x3 tent upsample with energy-conserving hardware scatter blending
    constexpr BlendDesc scatterBlend{
        true,
        BlendFactor::BlendFactor,
        BlendFactor::InvBlendFactor,
        BlendOp::Add,
        0x0F,
        false,
    };
    const Color scatterFactor(clean.scatter, clean.scatter, clean.scatter, 1.0f);

    {
        GA_PROFILE_SCOPE_CAT("Bloom::Upsample", ProfileCategory::PostProcess);
        for (size_t i = data.mips.size() - 1; i > 0; --i)
    {
        auto* src = data.mips[i].get();
        auto* dst = data.mips[i - 1].get();
        const unsigned dstW = dst->GetDesc().nWidth;
        const unsigned dstH = dst->GetDesc().nHeight;
        const unsigned mipSrcW = src->GetDesc().nWidth;
        const unsigned mipSrcH = src->GetDesc().nHeight;

        RenderPassDesc pass{};
        pass.colorTarget = dst;
        pass.viewportWidth = dstW;
        pass.viewportHeight = dstH;
        pass.clearColor = false;
        pass.resetBlendState = false;
        pass.debugName = "BloomUpsample";
        const ScopedRenderPass scope(device, pass);
        if (!scope)
        {
            error = "Could not begin a bloom upsample pass.";
            return nullptr;
        }
        if (!device.SetBlendState(scatterBlend, scatterFactor))
        {
            error = "Could not set the bloom upsample blend state.";
            return nullptr;
        }

        data.upsample.view.Set(data.upsampleParams, Vector4f(
            1.0f / static_cast<float>(dstW),
            1.0f / static_cast<float>(dstH),
            clean.filterRadius / static_cast<float>(mipSrcW),
            clean.filterRadius / static_cast<float>(mipSrcH)));
        data.upsample.material.SetTexture(data.upsampleSourceMip, src);
        const bool drawn = data.upsample.Draw(data.triangle);
        data.upsample.material.SetTexture(data.upsampleSourceMip, nullptr);
        if (!drawn)
        {
            error = "Could not draw a bloom upsample pass.";
            return nullptr;
        }
    }
    }

    return data.mips[0].get();
}

} // namespace Aurora
