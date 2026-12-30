#include "Core/stdheader.h"
#if !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
#include "Render/Reflections/ReflectionPyramid.h"

#include "Core/Profiler.h"
#include "Shader/ShaderAsset.h"

#include <algorithm>

namespace Aurora
{
void ReflectionPyramid::Reset()
{
    ready_ = false;
    generation_ = 0;
    shader_.reset();
    color_.reset();
    depth_.reset();
}

bool ReflectionPyramid::Prepare(IShaderAssetLibrary& assets, RenderTarget* color, RenderTarget* depth,
    std::string& error)
{
    ready_ = false;
    error.clear();
    GA_PROFILE_SCOPE_CAT("ReflectionPyramid::Prepare", ProfileCategory::Render);
    if (!GRenderDevice || !GRenderDevice->GetCapabilities().compute || !color || !depth)
    {
        error = "Reflection pyramids require compute and both scene targets.";
        return false;
    }
    const auto& c = color->GetDesc();
    const auto& z = depth->GetDesc();
    if (c.nFormat != Surface::FMT_A16B16G16R16F || z.nFormat != Surface::FMT_D32F ||
        !c.nWidth || !c.nHeight || c.nWidth != z.nWidth || c.nHeight != z.nHeight ||
        c.bMultiSample || z.bMultiSample)
    {
        error = "Reflection pyramids require matching single-sample RGBA16F and D32F targets.";
        return false;
    }

    if (generation_ != GRenderDevice->GetDeviceGeneration()) Reset();
    if (!shader_)
    {
        const auto asset = assets.Load(ShaderId, error);
        if (!asset || asset->compute.bytecode.empty())
        {
            if (error.empty()) error = "Missing ssr-pyramid compute shader.";
            return false;
        }
        const auto& code = asset->compute.bytecode;
        shader_ = GRenderDevice->CreateShaderStage(ShaderStage::Compute, asset->id, code.data(), code.size());
        if (!shader_)
        {
            error = "Could not create the reflection pyramid shader.";
            return false;
        }
        generation_ = GRenderDevice->GetDeviceGeneration();
    }

    if (!color_ || color_->GetDesc().nWidth != c.nWidth || color_->GetDesc().nHeight != c.nHeight)
    {
        Texture::Desc desc{};
        desc.nWidth = c.nWidth;
        desc.nHeight = c.nHeight;
        desc.nDepth = 1;
        desc.nMipLevels = 0; // Both desktop RHIs allocate the full chain.
        desc.nFormat = Surface::FMT_A16B16G16R16F;
        auto nextColor = GRenderDevice->CreateComputeTexture(desc);
        desc.nFormat = Surface::FMT_R32F;
        auto nextDepth = GRenderDevice->CreateComputeTexture(desc);
        if (!nextColor || !nextDepth || !nextColor->GetDesc().nMipLevels ||
            nextColor->GetDesc().nMipLevels != nextDepth->GetDesc().nMipLevels)
        {
            error = "Could not allocate matching reflection pyramids.";
            return false;
        }
        color_ = std::move(nextColor);
        depth_ = std::move(nextDepth);
    }

    for (uint32 mip = 0; mip < color_->GetDesc().nMipLevels; ++mip)
    {
        // Render targets expose a full SRV. Later dispatches bind only the
        // previous mip as a read view, disjoint from the two output views.
        const uint32 src = mip ? mip - 1 : TextureView::kAllMips;
        const ComputeTextureBinding inputs[] = {
            {0, {mip ? color_.get() : color, src, 0}},
            {1, {mip ? depth_.get() : depth, src, 0}}};
        const ComputeRWTextureBinding outputs[] = {{0, color_.get(), mip, 0}, {1, depth_.get(), mip, 0}};
        ComputeDispatchDesc desc{};
        desc.shader = shader_.get();
        desc.srvTextures = inputs;
        desc.srvTextureCount = 2;
        desc.uavTextures = outputs;
        desc.uavTextureCount = 2;
        desc.groupCountX = ((std::max)(1u, c.nWidth >> mip) + 7u) / 8u;
        desc.groupCountY = ((std::max)(1u, c.nHeight >> mip) + 7u) / 8u;
        desc.groupCountZ = 1;
        desc.recordInFrame = true;
        desc.allowBetweenPasses = true;
        desc.debugName = mip ? "ReflectionReduce" : "ReflectionCopy";
        if (!GRenderDevice->DispatchCompute(desc))
        {
            error = "Reflection pyramid dispatch failed at mip " + std::to_string(mip) + ".";
            return false;
        }
    }
    ready_ = true;
    return true;
}
} // namespace Aurora
#endif
