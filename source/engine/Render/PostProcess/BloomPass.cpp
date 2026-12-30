#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/PostProcess/BloomPass.h"
#include "Render/Common/FullscreenDraw.h"
#include "Resource/Texture.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{

struct PrefilterParams
{
    Vector4f viewport, invSizes, threshold, exposureClamp;
};
static_assert(sizeof(PrefilterParams) == 64);

constexpr SamplerDesc LinearClamp{TextureFilter::Linear, TextureAddress::Clamp,
    TextureAddress::Clamp, TextureAddress::Clamp};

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

    std::unique_ptr<GPUShaderObject> computeShader;
    std::unique_ptr<GPUBuffer> computeParams;
    std::unique_ptr<Texture> prefiltered;
    FullscreenProgram finalUpsample;
    ShaderProgram::Parameter finalParams, finalSource, finalBase, finalScatter;

    void LoadCompute(IShaderAssetLibrary& assets);
    bool TryCompute(Texture& source, const PrefilterParams& params);

    std::vector<std::unique_ptr<RenderTarget>> mips;
    unsigned cachedVpW = 0;
    unsigned cachedVpH = 0;
    unsigned cachedMaxMips = 0;
};

void BloomPass::Resources::LoadCompute(IShaderAssetLibrary& assets)
{
    // Optional pair. Old shader packs still provide the complete pixel path.
    if (!GRenderDevice->SupportsCompute() || !assets.Contains(ComputePrefilterShaderId) ||
        !assets.Contains(FinalUpsampleShaderId))
        return;
    std::string error;
    auto asset = assets.Load(ComputePrefilterShaderId, error);
    if (!asset || asset->pass != ComputePass || asset->compute.bytecode.empty() ||
        !finalUpsample.Create(assets, FinalUpsampleShaderId, triangle, error))
        return;
    const auto& program = finalUpsample.program;
    finalParams = program.Find(ShaderScope::View, "UpsampleParams");
    finalScatter = program.Find(ShaderScope::View, "Scatter");
    finalSource = program.FindShaderResource(ShaderValueType::Texture2D, "SourceMip");
    finalBase = program.FindShaderResource(ShaderValueType::Texture2D, "Prefiltered");
    const auto sampler = program.FindShaderResource(ShaderValueType::Sampler, "SourceSampler");
    if (!finalUpsample.view.Set(finalParams, Vector4f(1, 1, 1, 1)) ||
        !finalUpsample.view.Set(finalScatter, 0.5f) ||
        !finalUpsample.material.SetTexture(finalSource, nullptr) ||
        !finalUpsample.material.SetTexture(finalBase, nullptr) ||
        !finalUpsample.material.SetSampler(sampler, &LinearClamp))
        return;
    const auto& code = asset->compute.bytecode;
    computeShader = GRenderDevice->CreateShaderStage(ShaderStage::Compute, ComputePrefilterShaderId,
        code.data(), code.size());
}

bool BloomPass::Resources::TryCompute(Texture& source, const PrefilterParams& params)
{
    if (!computeShader || mips.size() < 2)
        return false;
    auto& device = *GRenderDevice;
    const auto& dst = mips.front()->GetDesc();
    if (!prefiltered)
    {
        Texture::Desc desc{};
        desc.nWidth = dst.nWidth;
        desc.nHeight = dst.nHeight;
        desc.nDepth = desc.nMipLevels = 1;
        desc.nFormat = Surface::FMT_A16B16G16R16F;
        prefiltered = device.CreateComputeTexture(desc);
        if (!prefiltered) return false;
    }
    if (!computeParams)
    {
        GPUBufferDesc desc{};
        desc.byteSize = sizeof(params);
        desc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
        desc.usage = GPUBufferUsage::Dynamic;
        computeParams = device.CreateBuffer(desc, &params);
        if (!computeParams) return false;
    }
    else if (!device.UpdateBuffer(*computeParams, &params, sizeof(params)))
        return false;

    const ComputeBufferBinding cb{0, computeParams.get()};
    const ComputeTextureBinding input{0, {&source}};
    const ComputeRWTextureBinding output{0, prefiltered.get()};
    const ComputeSamplerBinding sampler{0, LinearClamp};
    ComputeDispatchDesc dispatch{};
    dispatch.debugName = "BloomPrefilterCompute";
    dispatch.recordInFrame = true;
    dispatch.shader = computeShader.get();
    dispatch.constantBuffers = &cb;
    dispatch.srvTextures = &input;
    dispatch.uavTextures = &output;
    dispatch.samplers = &sampler;
    dispatch.constantCount = dispatch.srvTextureCount = dispatch.uavTextureCount = dispatch.samplerCount = 1;
    dispatch.groupCountX = (dst.nWidth + 7) / 8;
    dispatch.groupCountY = (dst.nHeight + 7) / 8;
    dispatch.groupCountZ = 1;
    // A nested view may reject compute. Retry on later views, since the same
    // resources can be usable once the enclosing graphics pass has ended.
    return device.DispatchCompute(dispatch);
}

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
        !pre.material.SetSampler(preSampler, &LinearClamp) ||
        !down.view.Set(next->downsampleInvSizes, Vector4f(1, 1, 1, 1)) ||
        !down.material.SetTexture(next->downsampleSourceMip, nullptr) ||
        !down.material.SetSampler(downSampler, &LinearClamp) ||
        !up.view.Set(next->upsampleParams, Vector4f(1, 1, 1, 1)) ||
        !up.material.SetTexture(next->upsampleSourceMip, nullptr) ||
        !up.material.SetSampler(upSampler, &LinearClamp))
    {
        error = "Invalid bloom shader parameters.";
        return false;
    }

    next->LoadCompute(assets);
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
        data.prefiltered.reset();
        data.mips = std::move(nextMips);
        data.cachedVpW = viewport.width;
        data.cachedVpH = viewport.height;
        data.cachedMaxMips = clean.maxMipCount;
    }

    auto& device = *GRenderDevice;
    const float srcInvW = 1.0f / static_cast<float>(srcDesc.nWidth);
    const float srcInvH = 1.0f / static_cast<float>(srcDesc.nHeight);

    // 1. Prefilter + initial 2x downsample. The shared sample lattice requires
    // exactly two source pixels per output pixel in both dimensions.
    bool computed = false;
    {
        GA_PROFILE_SCOPE_CAT("Bloom::Prefilter", ProfileCategory::PostProcess);
        auto* dst = data.mips[0].get();
        const unsigned dstW = dst->GetDesc().nWidth;
        const unsigned dstH = dst->GetDesc().nHeight;
        const float knee = clean.threshold * clean.softKnee;
        const PrefilterParams params{
            Vector4f(static_cast<float>(viewport.x), static_cast<float>(viewport.y),
                static_cast<float>(viewport.x + viewport.width), static_cast<float>(viewport.y + viewport.height)),
            Vector4f(1.0f / dstW, 1.0f / dstH, srcInvW, srcInvH),
            Vector4f(clean.threshold, clean.threshold - knee, 2.0f * knee, 0.25f / (std::max)(knee, 1e-5f)),
            Vector4f(std::exp2(exposureEv), clean.clampMax, clean.karisAverage ? 1.0f : 0.0f, 0.0f)};
        computed = viewport.width == srcDesc.nWidth && viewport.height == srcDesc.nHeight &&
            viewport.width == 2 * dstW && viewport.height == 2 * dstH && data.TryCompute(sceneColor, params);
        if (!computed)
        {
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

            data.prefilter.view.Set(data.prefilterViewport, params.viewport);
            data.prefilter.view.Set(data.prefilterInvSizes, params.invSizes);
            data.prefilter.view.Set(data.prefilterThreshold, params.threshold);
            data.prefilter.view.Set(data.prefilterExposureClamp, params.exposureClamp);
            data.prefilter.material.SetTexture(data.prefilterSceneColor, &sceneColor);
            const bool drawn = data.prefilter.Draw(data.triangle);
            data.prefilter.material.SetTexture(data.prefilterSceneColor, nullptr);
            if (!drawn)
            {
                error = "Could not draw the bloom prefilter pass.";
                return nullptr;
            }
        }
    }

    // 2. Progressive 13-tap downsample chain
    {
        GA_PROFILE_SCOPE_CAT("Bloom::Downsample", ProfileCategory::PostProcess);
        for (size_t i = 1; i < data.mips.size(); ++i)
    {
        Texture* src = computed && i == 1 ? data.prefiltered.get() : data.mips[i - 1].get();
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
        const bool combine = computed && i == 1;
        pass.resetBlendState = combine;
        pass.debugName = "BloomUpsample";
        const ScopedRenderPass scope(device, pass);
        if (!scope)
        {
            error = "Could not begin a bloom upsample pass.";
            return nullptr;
        }
        if (!combine && !device.SetBlendState(scatterBlend, scatterFactor))
        {
            error = "Could not set the bloom upsample blend state.";
            return nullptr;
        }

        // Storage textures cannot be attached for blending. On the last step
        // read the prefilter explicitly and write the same scatter mix to mip 0.
        auto& up = combine ? data.finalUpsample : data.upsample;
        const auto& source = combine ? data.finalSource : data.upsampleSourceMip;
        if (combine)
        {
            up.view.Set(data.finalScatter, clean.scatter);
            up.material.SetTexture(data.finalBase, data.prefiltered.get());
        }
        up.view.Set(combine ? data.finalParams : data.upsampleParams, Vector4f(
            1.0f / static_cast<float>(dstW),
            1.0f / static_cast<float>(dstH),
            clean.filterRadius / static_cast<float>(mipSrcW),
            clean.filterRadius / static_cast<float>(mipSrcH)));
        up.material.SetTexture(source, src);
        const bool drawn = up.Draw(data.triangle);
        up.material.SetTexture(source, nullptr);
        if (combine) up.material.SetTexture(data.finalBase, nullptr);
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
