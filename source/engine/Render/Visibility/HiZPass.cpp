#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/Visibility/HiZPass.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Aurora
{
namespace
{

uint32 ComputeMipCount(uint32 width, uint32 height)
{
    uint32 mips = 1u;
    uint32 dim = (std::max)(width, height);
    while (dim > 1u && mips < HiZPass::kMaxMips)
    {
        dim >>= 1u;
        ++mips;
    }
    return mips;
}

uint32 DivRoundUp(uint32 value, uint32 group)
{
    return (value + group - 1u) / group;
}

} // namespace

bool HiZPass::Initialize(IShaderAssetLibrary& assets, std::string& error)
{
    error.clear();
    Reset();
    if (!GRenderDevice)
    {
        error = "HiZPass: render device unavailable.";
        return false;
    }
    const RenderDeviceCaps caps = GRenderDevice->GetCapabilities();
    if (!caps.compute)
    {
        error = "HiZPass: render device does not support compute shaders.";
        return false;
    }

    copyShaderAsset_ = assets.Load(CopyShaderId, error);
    if (!copyShaderAsset_ || copyShaderAsset_->compute.bytecode.empty())
    {
        if (error.empty())
            error = "HiZPass: missing compute stage in hiz-copy shader.";
        return false;
    }
    downsampleShaderAsset_ = assets.Load(DownsampleShaderId, error);
    if (!downsampleShaderAsset_ || downsampleShaderAsset_->compute.bytecode.empty())
    {
        if (error.empty())
            error = "HiZPass: missing compute stage in hiz-downsample shader.";
        return false;
    }

    copyShader_ = GRenderDevice->CreateShaderStage(
        ShaderStage::Compute, copyShaderAsset_->id,
        copyShaderAsset_->compute.bytecode.data(), copyShaderAsset_->compute.bytecode.size());
    if (!copyShader_)
    {
        error = "HiZPass: failed to create hiz-copy compute shader object.";
        return false;
    }
    downsampleShader_ = GRenderDevice->CreateShaderStage(
        ShaderStage::Compute, downsampleShaderAsset_->id,
        downsampleShaderAsset_->compute.bytecode.data(), downsampleShaderAsset_->compute.bytecode.size());
    if (!downsampleShader_)
    {
        error = "HiZPass: failed to create hiz-downsample compute shader object.";
        return false;
    }

    deviceGeneration_ = GRenderDevice->GetDeviceGeneration();
    initialized_ = true;
    return true;
}

void HiZPass::Reset()
{
    initialized_ = false;
    deviceGeneration_ = 0u;
    copyShader_.reset();
    downsampleShader_.reset();
    copyShaderAsset_.reset();
    downsampleShaderAsset_.reset();
    sceneDepthTarget_.reset();
    hiZPyramid_.reset();
    for (auto& cb : mipParamBuffers_)
        cb.reset();
    depthWidth_ = 0u;
    depthHeight_ = 0u;
    hiZWidth_ = 0u;
    hiZHeight_ = 0u;
    mipCount_ = 0u;
}

bool HiZPass::EnsureTargets(uint32 width, uint32 height, std::string& error)
{
    error.clear();
    if (!initialized_ || !GRenderDevice)
    {
        error = "HiZPass is not initialized.";
        return false;
    }
    if (width == 0u || height == 0u)
    {
        error = "HiZPass requires non-zero dimensions.";
        return false;
    }
    const std::uint64_t gen = GRenderDevice->GetDeviceGeneration();
    if (gen != deviceGeneration_)
    {
        sceneDepthTarget_.reset();
        hiZPyramid_.reset();
        for (auto& cb : mipParamBuffers_)
            cb.reset();
        copyShader_.reset();
        downsampleShader_.reset();
        if (copyShaderAsset_ && !copyShaderAsset_->compute.bytecode.empty())
        {
            copyShader_ = GRenderDevice->CreateShaderStage(
                ShaderStage::Compute, copyShaderAsset_->id,
                copyShaderAsset_->compute.bytecode.data(), copyShaderAsset_->compute.bytecode.size());
        }
        if (downsampleShaderAsset_ && !downsampleShaderAsset_->compute.bytecode.empty())
        {
            downsampleShader_ = GRenderDevice->CreateShaderStage(
                ShaderStage::Compute, downsampleShaderAsset_->id,
                downsampleShaderAsset_->compute.bytecode.data(), downsampleShaderAsset_->compute.bytecode.size());
        }
        if (!copyShader_ || !downsampleShader_)
        {
            error = "HiZPass: failed to rebuild compute shaders after device reset.";
            return false;
        }
        depthWidth_ = 0u;
        depthHeight_ = 0u;
        deviceGeneration_ = gen;
    }

    if (sceneDepthTarget_ && hiZPyramid_ && depthWidth_ == width && depthHeight_ == height)
        return true;

    const uint32 hizW = (std::max)(1u, (width + 1u) / 2u);
    const uint32 hizH = (std::max)(1u, (height + 1u) / 2u);
    const uint32 mips = ComputeMipCount(hizW, hizH);

    auto depthTarget = GRenderDevice->CreateDepthTarget(width, height, Surface::FMT_D32F);
    if (!depthTarget)
    {
        error = "HiZPass: failed to create D32F scene depth target.";
        return false;
    }

    Texture::Desc pyramidDesc{};
    pyramidDesc.nWidth = hizW;
    pyramidDesc.nHeight = hizH;
    pyramidDesc.nDepth = 1u;
    pyramidDesc.nMipLevels = mips;
    pyramidDesc.nFormat = Surface::FMT_R32F;
    auto pyramid = GRenderDevice->CreateComputeTexture(pyramidDesc);
    if (!pyramid)
    {
        error = "HiZPass: failed to create multi-mip R32F Hi-Z pyramid texture.";
        return false;
    }

    for (uint32 m = 0u; m < mips; ++m)
    {
        MipParams params{};
        if (m == 0u)
        {
            params.srcWidth = width;
            params.srcHeight = height;
            params.dstWidth = hizW;
            params.dstHeight = hizH;
        }
        else
        {
            params.srcWidth = (std::max)(1u, hizW >> (m - 1u));
            params.srcHeight = (std::max)(1u, hizH >> (m - 1u));
            params.dstWidth = (std::max)(1u, hizW >> m);
            params.dstHeight = (std::max)(1u, hizH >> m);
        }

        if (!mipParamBuffers_[m])
        {
            GPUBufferDesc cbDesc{};
            cbDesc.byteSize = sizeof(MipParams);
            cbDesc.usage = GPUBufferUsage::Dynamic;
            cbDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
            mipParamBuffers_[m] = GRenderDevice->CreateBuffer(cbDesc, &params);
            if (!mipParamBuffers_[m])
            {
                error = "HiZPass: failed to create per-mip constant buffer.";
                return false;
            }
        }
        else if (!GRenderDevice->UpdateBuffer(*mipParamBuffers_[m], &params, sizeof(MipParams)))
        {
            error = "HiZPass: failed to update per-mip constant buffer.";
            return false;
        }
    }

    sceneDepthTarget_ = std::move(depthTarget);
    hiZPyramid_ = std::move(pyramid);
    depthWidth_ = width;
    depthHeight_ = height;
    hiZWidth_ = hizW;
    hiZHeight_ = hizH;
    mipCount_ = mips;
    return true;
}

bool HiZPass::BeginDepthPrepass(uint32 width, uint32 height, std::string& error)
{
    if (!EnsureTargets(width, height, error))
        return false;

    RenderPassDesc pass{};
    pass.colorTarget = nullptr;
    pass.depthTarget = sceneDepthTarget_.get();
    pass.viewportWidth = width;
    pass.viewportHeight = height;
    pass.clearColor = false;
    pass.clearDepth = true;
    pass.clearDepthValue = 1.0f;
    pass.debugName = "DepthPrepass";
    if (!GRenderDevice->BeginRenderPass(pass))
    {
        error = "HiZPass: BeginRenderPass failed for DepthPrepass.";
        return false;
    }
    GRenderDevice->SetDepthStencilState(DepthStencilDesc{true, true, CompareFunc::Less});
    GRenderDevice->SetRasterizerState(RasterizerDesc{true, CullMode::Back, FillMode::Solid});
    GRenderDevice->SetBlendState(BlendDesc{false});
    return true;
}

void HiZPass::EndDepthPrepass()
{
    if (GRenderDevice)
        GRenderDevice->EndRenderPass();
}

bool HiZPass::BuildPyramid(std::string& error)
{
    GA_PROFILE_SCOPE_CAT("HiZPass::BuildPyramid", ProfileCategory::Render);
    error.clear();
    if (!IsReady() || !GRenderDevice || !copyShader_ || !downsampleShader_)
    {
        error = "HiZPass::BuildPyramid called before targets or shaders are ready.";
        return false;
    }

    // Mip 0: SceneDepth (depthWidth x depthHeight) -> HiZPyramid mip 0 (hiZWidth x hiZHeight)
    {
        const ComputeBufferBinding cb{0u, mipParamBuffers_[0].get()};
        const ComputeTextureBinding srv{0u, TextureView{sceneDepthTarget_.get(), TextureView::kAllMips, 0u}};
        const ComputeRWTextureBinding uav{0u, hiZPyramid_.get(), 0u, 0u};

        ComputeDispatchDesc desc{};
        desc.shader = copyShader_.get();
        desc.groupCountX = DivRoundUp(hiZWidth_, 8u);
        desc.groupCountY = DivRoundUp(hiZHeight_, 8u);
        desc.groupCountZ = 1u;
        desc.constantBuffers = &cb;
        desc.constantCount = 1u;
        desc.srvTextures = &srv;
        desc.srvTextureCount = 1u;
        desc.uavTextures = &uav;
        desc.uavTextureCount = 1u;
        desc.recordInFrame = true;
        desc.debugName = "HiZCopyMip0";

        if (!GRenderDevice->DispatchCompute(desc))
        {
            error = "HiZPass: hiz-copy dispatch failed.";
            return false;
        }
    }

    // Mip 1..N-1: HiZPyramid mip (m-1) -> HiZPyramid mip m
    for (uint32 m = 1u; m < mipCount_; ++m)
    {
        const uint32 dstW = (std::max)(1u, hiZWidth_ >> m);
        const uint32 dstH = (std::max)(1u, hiZHeight_ >> m);

        const ComputeBufferBinding cb{0u, mipParamBuffers_[m].get()};
        const ComputeTextureBinding srv{0u, TextureView{hiZPyramid_.get(), m - 1u, 0u}};
        const ComputeRWTextureBinding uav{0u, hiZPyramid_.get(), m, 0u};

        ComputeDispatchDesc desc{};
        desc.shader = downsampleShader_.get();
        desc.groupCountX = DivRoundUp(dstW, 8u);
        desc.groupCountY = DivRoundUp(dstH, 8u);
        desc.groupCountZ = 1u;
        desc.constantBuffers = &cb;
        desc.constantCount = 1u;
        desc.srvTextures = &srv;
        desc.srvTextureCount = 1u;
        desc.uavTextures = &uav;
        desc.uavTextureCount = 1u;
        desc.recordInFrame = true;
        desc.debugName = "HiZDownsample";

        if (!GRenderDevice->DispatchCompute(desc))
        {
            error = "HiZPass: hiz-downsample dispatch failed at mip " + std::to_string(m) + ".";
            return false;
        }
    }
    return true;
}

static bool EncodeDepth(const std::vector<float>& depths, std::vector<std::uint8_t>& outRgba,
    float& outMinDepth, float& outMaxDepth)
{
    float minD = 1.0f;
    float maxD = 0.0f;
    for (float d : depths)
    {
        if (std::isfinite(d))
        {
            minD = (std::min)(minD, d);
            maxD = (std::max)(maxD, d);
        }
    }
    outMinDepth = minD;
    outMaxDepth = maxD;

    outRgba.resize(depths.size() * 4u, 255u);
    const float span = (maxD > minD + 1e-6f) ? (maxD - minD) : 1.0f;
    for (size_t i = 0; i < depths.size(); ++i)
    {
        const float d = std::isfinite(depths[i]) ? std::clamp(depths[i], 0.0f, 1.0f) : 1.0f;
        const float vis = (d >= 0.99999f) ? 0.0f : std::pow(1.0f - std::clamp((d - minD) / span, 0.0f, 1.0f), 0.45f);
        const auto byte = static_cast<std::uint8_t>(std::lround(std::clamp(vis, 0.0f, 1.0f) * 255.0f));
        outRgba[i * 4u + 0u] = byte;
        outRgba[i * 4u + 1u] = byte;
        outRgba[i * 4u + 2u] = byte;
        outRgba[i * 4u + 3u] = 255u;
    }
    return true;
}

bool HiZPass::ExportDepthRgba8(RenderTarget& depth, std::vector<std::uint8_t>& outRgba,
    uint32& outWidth, uint32& outHeight, float& outMinDepth, float& outMaxDepth, std::string& error)
{
    error.clear();
    outRgba.clear();
    outWidth = depth.GetDesc().nWidth;
    outHeight = depth.GetDesc().nHeight;
    std::vector<float> depths(static_cast<size_t>(outWidth) * outHeight);
    if (!GRenderDevice || depth.GetDesc().nFormat != Surface::FMT_D32F ||
        !GRenderDevice->ReadTexture2D(depth, depths.data(), depths.size() * sizeof(float)))
    {
        error = "Failed to read back the scene depth target.";
        return false;
    }
    return EncodeDepth(depths, outRgba, outMinDepth, outMaxDepth);
}

bool HiZPass::ExportDepthOrMipRgba8(int mipLevel,
    std::vector<std::uint8_t>& outRgba,
    uint32& outWidth,
    uint32& outHeight,
    float& outMinDepth,
    float& outMaxDepth,
    std::string& error) const
{
    error.clear();
    outRgba.clear();
    outWidth = 0u;
    outHeight = 0u;
    outMinDepth = 1.0f;
    outMaxDepth = 0.0f;
    if (!IsReady() || !GRenderDevice)
    {
        error = "Hi-Z targets are not available.";
        return false;
    }

    if (mipLevel < 0)
        return ExportDepthRgba8(*sceneDepthTarget_, outRgba, outWidth, outHeight, outMinDepth, outMaxDepth, error);
    std::vector<float> depths;
    {
        if (static_cast<uint32>(mipLevel) >= mipCount_)
        {
            error = "Hi-Z mip index out of range.";
            return false;
        }
        uint32 w = hiZWidth_;
        uint32 h = hiZHeight_;
        depths.resize(static_cast<size_t>(w) * h, 1.0f);
        if (!GRenderDevice->ReadTexture2D(*hiZPyramid_, depths.data(), depths.size() * sizeof(float)))
        {
            error = "Failed to readback Hi-Z pyramid mip 0.";
            return false;
        }
        // Apply identical conservative odd-edge max reduction on CPU for mip > 0.
        for (int m = 1; m <= mipLevel; ++m)
        {
            const uint32 dstW = (std::max)(1u, w >> 1u);
            const uint32 dstH = (std::max)(1u, h >> 1u);
            std::vector<float> next(static_cast<size_t>(dstW) * dstH, 0.0f);
            auto load = [&](uint32 x, uint32 y) -> float {
                x = (std::min)(x, w - 1u);
                y = (std::min)(y, h - 1u);
                return depths[static_cast<size_t>(y) * w + x];
            };
            for (uint32 y = 0u; y < dstH; ++y)
            {
                for (uint32 x = 0u; x < dstW; ++x)
                {
                    const uint32 sx = x * 2u;
                    const uint32 sy = y * 2u;
                    float d = (std::max)({load(sx, sy), load(sx + 1u, sy), load(sx, sy + 1u), load(sx + 1u, sy + 1u)});
                    const bool ex = ((w & 1u) != 0u) && (x == dstW - 1u) && (sx + 2u < w);
                    const bool ey = ((h & 1u) != 0u) && (y == dstH - 1u) && (sy + 2u < h);
                    if (ex) d = (std::max)({d, load(sx + 2u, sy), load(sx + 2u, sy + 1u)});
                    if (ey) d = (std::max)({d, load(sx, sy + 2u), load(sx + 1u, sy + 2u)});
                    if (ex && ey) d = (std::max)(d, load(sx + 2u, sy + 2u));
                    next[static_cast<size_t>(y) * dstW + x] = d;
                }
            }
            depths = std::move(next);
            w = dstW;
            h = dstH;
        }
        outWidth = w;
        outHeight = h;
    }

    return EncodeDepth(depths, outRgba, outMinDepth, outMaxDepth);
}

} // namespace Aurora
