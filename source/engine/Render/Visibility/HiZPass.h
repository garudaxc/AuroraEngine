#pragma once

#include "Render/RHI/Renderer.h"
#include "Resource/Texture.h"
#include "Shader/ShaderAsset.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

// Manages a shared depth target for the same-frame Occluder Depth Pre-pass and builds
// a conservative max-reduction Hi-Z depth pyramid (safe for arbitrary odd resolutions).
class HiZPass
{
public:
    static constexpr char CopyShaderId[] = "hiz-copy";
    static constexpr char DownsampleShaderId[] = "hiz-downsample";
    static constexpr std::uint32_t kMaxMips = 16u;

    bool Initialize(IShaderAssetLibrary& assets, std::string& error);
    void Reset();

    bool IsInitialized() const { return initialized_; }
    bool IsReady() const { return initialized_ && sceneDepthTarget_ != nullptr && hiZPyramid_ != nullptr && mipCount_ > 0u; }

    bool EnsureTargets(uint32 width, uint32 height, std::string& error);

    // Top-level Depth Pre-pass (must be called while GRenderDevice outputStack is empty).
    bool BeginDepthPrepass(uint32 width, uint32 height, std::string& error);
    void EndDepthPrepass();

    // Builds the full conservative Hi-Z mip chain from sceneDepthTarget_ (must be called outside any RenderPass).
    bool BuildPyramid(std::string& error);

    RenderTarget* DepthTarget() const { return sceneDepthTarget_.get(); }
    Texture* PyramidTexture() const { return hiZPyramid_.get(); }
    uint32 DepthWidth() const { return depthWidth_; }
    uint32 DepthHeight() const { return depthHeight_; }
    uint32 HiZWidth() const { return hiZWidth_; }
    uint32 HiZHeight() const { return hiZHeight_; }
    uint32 MipCount() const { return mipCount_; }

    // Also used for full scene depth from HDR views without an occluder prepass.
    static bool ExportDepthRgba8(RenderTarget& depth, std::vector<std::uint8_t>& outRgba,
        uint32& outWidth, uint32& outHeight, float& outMinDepth, float& outMaxDepth, std::string& error);

    // Exports sceneDepthTarget_ (mipLevel < 0) or Hi-Z mip level [0..mipCount-1] into RGBA8 grayscale pixels
    // along with exact [minDepth, maxDepth] readback statistics.
    bool ExportDepthOrMipRgba8(int mipLevel,
        std::vector<std::uint8_t>& outRgba,
        uint32& outWidth,
        uint32& outHeight,
        float& outMinDepth,
        float& outMaxDepth,
        std::string& error) const;

private:
    struct alignas(16) MipParams
    {
        std::uint32_t srcWidth = 0u;
        std::uint32_t srcHeight = 0u;
        std::uint32_t dstWidth = 0u;
        std::uint32_t dstHeight = 0u;
    };
    static_assert(sizeof(MipParams) == 16, "Hi-Z MipParams must be 16 bytes.");

    bool initialized_ = false;
    std::uint64_t deviceGeneration_ = 0u;
    std::shared_ptr<const ShaderAsset> copyShaderAsset_;
    std::shared_ptr<const ShaderAsset> downsampleShaderAsset_;
    std::unique_ptr<GPUShaderObject> copyShader_;
    std::unique_ptr<GPUShaderObject> downsampleShader_;

    std::unique_ptr<RenderTarget> sceneDepthTarget_;
    std::unique_ptr<Texture> hiZPyramid_;
    // Independent per-mip constant buffers avoid same-command-buffer overwrite hazards on Vulkan.
    std::array<std::unique_ptr<GPUBuffer>, kMaxMips> mipParamBuffers_;

    uint32 depthWidth_ = 0u;
    uint32 depthHeight_ = 0u;
    uint32 hiZWidth_ = 0u;
    uint32 hiZHeight_ = 0u;
    uint32 mipCount_ = 0u;
};

} // namespace Aurora
