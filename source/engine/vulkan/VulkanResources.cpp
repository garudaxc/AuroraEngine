#include "vulkan/VulkanInternal.h"
#include "Render/RHI/RenderProfile.h"
#include "Resource/FileSystem.h"
#include "stb/stb_image.h"

namespace Aurora
{
namespace VulkanDetail
{

bool RenderDeviceVulkan::SupportsTextureFormat(Surface::Format format) const
{
    if ((format == Surface::FMT_ASTC_4x4_UNORM || format == Surface::FMT_ASTC_4x4_SRGB ||
            format == Surface::FMT_ASTC_6x6_UNORM || format == Surface::FMT_ASTC_6x6_SRGB) &&
        !supportsAstcLdr_)
        return false;
    if ((format == Surface::FMT_BC1_UNORM || format == Surface::FMT_BC1_SRGB ||
            format == Surface::FMT_BC4_UNORM || format == Surface::FMT_BC5_UNORM ||
            format == Surface::FMT_BC7_UNORM || format == Surface::FMT_BC7_SRGB) &&
        !supportsBc_)
        return false;
    const VkFormat vkFormat = MapVulkanFormat(format);
    if (vkFormat == VK_FORMAT_UNDEFINED)
        return false;
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(physical_, vkFormat, &props);
    return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
}

std::unique_ptr<Texture> RenderDeviceVulkan::CreateTexture2DMips(const Texture::Desc& desc,
    const Texture::InitialData* mips, size_t mipCount, bool generateMips)
{
    if (!mips || mipCount == 0 || desc.nDepth != 1 || desc.nUsage != Surface::USAGE_DEFAULT ||
        desc.bMultiSample || !desc.nWidth || !desc.nHeight)
        return {};
    if (!SupportsTextureFormat(desc.nFormat))
        return {};
    const VkFormat format = MapVulkanFormat(desc.nFormat);
    const bool compressed = Surface::IsCompressed(desc.nFormat);
    if (generateMips && (compressed || desc.bDynamic))
        return {};

    try
    {
        uint32 finalMips = 1;
        bool useBlitGen = false;
        if (generateMips)
        {
            VkFormatProperties props{};
            vkGetPhysicalDeviceFormatProperties(physical_, format, &props);
            const VkFormatFeatureFlags required =
                VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if ((props.optimalTilingFeatures & required) == required)
            {
                uint32 maxDim = (std::max)(desc.nWidth, desc.nHeight);
                finalMips = 1;
                while (maxDim > 1)
                {
                    maxDim >>= 1;
                    ++finalMips;
                }
                if (desc.nMipLevels > 0 && desc.nMipLevels < finalMips)
                    finalMips = desc.nMipLevels;
                useBlitGen = finalMips > 1;
            }
        }
        else
        {
            finalMips = static_cast<uint32>(mipCount);
        }

        const uint32 blockExtent = Surface::GetBlockExtent(desc.nFormat);
        const uint32 blockBytes = Surface::GetBlockBytes(desc.nFormat);

        const size_t uploadCount = useBlitGen ? 1 : finalMips;
        VkDeviceSize totalStagingSize = 0;
        std::vector<VkDeviceSize> offsets(uploadCount);
        for (size_t mip = 0; mip < uploadCount; ++mip)
        {
            const uint32 mw = (std::max)(1u, desc.nWidth >> mip);
            const uint32 mh = (std::max)(1u, desc.nHeight >> mip);
            const size_t blocksX = (static_cast<size_t>(mw) + blockExtent - 1) / blockExtent;
            const size_t blocksY = (static_cast<size_t>(mh) + blockExtent - 1) / blockExtent;
            const size_t tightRow = blocksX * blockBytes;
            const size_t mipBytes = tightRow * blocksY;
            const auto& sub = mips[mip];
            if (!sub.pixels)
                return {};
            if (compressed)
            {
                if (sub.size < mipBytes)
                    return {};
            }
            else
            {
                if (sub.rowPitch < tightRow || sub.size < tightRow ||
                    (sub.size - tightRow) / sub.rowPitch < mh - 1)
                    return {};
            }
            totalStagingSize = (totalStagingSize + 15u) & ~VkDeviceSize{15u};
            offsets[mip] = totalStagingSize;
            totalStagingSize += mipBytes;
        }

        const VkExtent2D size{desc.nWidth, desc.nHeight};
        const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            (compressed ? 0u : VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        auto image = AllocateImage(size, format, usage, VK_IMAGE_ASPECT_COLOR_BIT, finalMips);
        auto staging = AllocateBuffer(totalStagingSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, HostMemory);

        std::vector<VkBufferImageCopy> copies(uploadCount);
        for (size_t mip = 0; mip < uploadCount; ++mip)
        {
            const uint32 mw = (std::max)(1u, desc.nWidth >> mip);
            const uint32 mh = (std::max)(1u, desc.nHeight >> mip);
            const size_t blocksX = (static_cast<size_t>(mw) + blockExtent - 1) / blockExtent;
            const size_t blocksY = (static_cast<size_t>(mh) + blockExtent - 1) / blockExtent;
            const size_t tightRow = blocksX * blockBytes;
            const auto& sub = mips[mip];
            uint8* dst = static_cast<uint8*>(staging->mapped) + offsets[mip];
            const uint8* src = static_cast<const uint8*>(sub.pixels);
            if (compressed)
            {
                std::memcpy(dst, src, tightRow * blocksY);
            }
            else
            {
                for (uint32 y = 0; y < mh; ++y)
                    std::memcpy(dst + y * tightRow, src + static_cast<size_t>(y) * sub.rowPitch, tightRow);
            }
            copies[mip] = {};
            copies[mip].bufferOffset = offsets[mip];
            copies[mip].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, static_cast<uint32>(mip), 0, 1};
            copies[mip].imageExtent = {mw, mh, 1};
        }

        Upload([&](VkCommandBuffer command) {
            ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_ASPECT_COLOR_BIT, finalMips, 1);
            vkCmdCopyBufferToImage(command, staging->buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                static_cast<uint32>(copies.size()), copies.data());

            if (useBlitGen)
            {
                int32 mipW = static_cast<int32>(desc.nWidth);
                int32 mipH = static_cast<int32>(desc.nHeight);
                for (uint32 i = 1; i < finalMips; ++i)
                {
                    VkImageMemoryBarrier toSrc{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                    toSrc.image = image->image;
                    toSrc.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    toSrc.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    toSrc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, 1};
                    toSrc.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    toSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                    toSrc.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    toSrc.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &toSrc);

                    const int32 nextW = (std::max)(1, mipW >> 1);
                    const int32 nextH = (std::max)(1, mipH >> 1);
                    VkImageBlit blit{};
                    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1};
                    blit.srcOffsets[1] = {mipW, mipH, 1};
                    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1};
                    blit.dstOffsets[1] = {nextW, nextH, 1};
                    vkCmdBlitImage(command,
                        image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        1, &blit, VK_FILTER_LINEAR);

                    VkImageMemoryBarrier toRead{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                    toRead.image = image->image;
                    toRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    toRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    toRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, 1};
                    toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                    toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    toRead.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                    toRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &toRead);

                    mipW = nextW;
                    mipH = nextH;
                }
                VkImageMemoryBarrier lastToRead{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                lastToRead.image = image->image;
                lastToRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                lastToRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                lastToRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, finalMips - 1, 1, 0, 1};
                lastToRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                lastToRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                lastToRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                lastToRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &lastToRead);
            }
            else
            {
                ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT, finalMips, 1);
            }
        });
        image->SetAllLayouts(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        Texture::Desc outDesc = desc;
        outDesc.nMipLevels = finalMips;
        return std::make_unique<TextureVulkan>(outDesc, Texture::TP_2D, std::move(image));
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan mipmapped texture upload: %s", e.what());
        return {};
    }
}

std::unique_ptr<Texture> RenderDeviceVulkan::CreateTexture2D(const Texture::Desc& desc,
    const Texture::InitialData& initial)
{
    if ((desc.nFormat != Surface::FMT_R8G8B8A8 && desc.nFormat != Surface::FMT_R8G8B8A8_SRGB &&
            desc.nFormat != Surface::FMT_R16F && desc.nFormat != Surface::FMT_R16_UNORM &&
            desc.nFormat != Surface::FMT_R16G16F &&
            desc.nFormat != Surface::FMT_A16B16G16R16F && desc.nFormat != Surface::FMT_A16B16G16R16 &&
            desc.nFormat != Surface::FMT_R32F && desc.nFormat != Surface::FMT_A32B32G32R32F) ||
        desc.nMipLevels != 1 || desc.nDepth != 1 || desc.nUsage != Surface::USAGE_DEFAULT ||
        desc.bMultiSample || !initial.pixels || !desc.nWidth || !desc.nHeight)
        return {};
    return CreateTexture2DMips(desc, &initial, 1, false);
}

std::unique_ptr<Texture> RenderDeviceVulkan::CreateTexture2DArray(const Texture::Desc& desc,
    const Texture::InitialData* subresources, size_t subresourceCount)
{
    if (!subresources || !desc.nWidth || !desc.nHeight || !desc.nDepth || !desc.nMipLevels ||
        desc.nUsage != Surface::USAGE_DEFAULT || desc.bDynamic || desc.bMultiSample ||
        subresourceCount != static_cast<size_t>(desc.nDepth) * desc.nMipLevels)
        return {};
    if (!SupportsTextureFormat(desc.nFormat))
        return {};
    const VkFormat format = MapVulkanFormat(desc.nFormat);
    if (format == VK_FORMAT_UNDEFINED)
        return {};
    const bool compressed = Surface::IsCompressed(desc.nFormat);
    const uint32 blockExtent = Surface::GetBlockExtent(desc.nFormat);
    const uint32 blockBytes = Surface::GetBlockBytes(desc.nFormat);

    try
    {
        VkDeviceSize totalStagingSize = 0;
        std::vector<VkDeviceSize> offsets(subresourceCount);
        for (uint32 layer = 0; layer < desc.nDepth; ++layer)
        {
            for (uint32 mip = 0; mip < desc.nMipLevels; ++mip)
            {
                const size_t idx = static_cast<size_t>(layer) * desc.nMipLevels + mip;
                const uint32 mw = (std::max)(1u, desc.nWidth >> mip);
                const uint32 mh = (std::max)(1u, desc.nHeight >> mip);
                const size_t blocksX = (static_cast<size_t>(mw) + blockExtent - 1) / blockExtent;
                const size_t blocksY = (static_cast<size_t>(mh) + blockExtent - 1) / blockExtent;
                const size_t tightRow = blocksX * blockBytes;
                const size_t mipBytes = tightRow * blocksY;
                const auto& sub = subresources[idx];
                if (!sub.pixels)
                    return {};
                if (compressed)
                {
                    if (sub.size < mipBytes)
                        return {};
                }
                else
                {
                    if (sub.rowPitch < tightRow || sub.size < tightRow ||
                        (sub.size - tightRow) / sub.rowPitch < mh - 1)
                        return {};
                }
                totalStagingSize = (totalStagingSize + 15u) & ~VkDeviceSize{15u};
                offsets[idx] = totalStagingSize;
                totalStagingSize += mipBytes;
            }
        }

        auto image = AllocateImage({desc.nWidth, desc.nHeight}, format,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, desc.nDepth,
            0, VK_IMAGE_VIEW_TYPE_2D_ARRAY);
        auto staging = AllocateBuffer(totalStagingSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, HostMemory);

        std::vector<VkBufferImageCopy> copies(subresourceCount);
        for (uint32 layer = 0; layer < desc.nDepth; ++layer)
        {
            for (uint32 mip = 0; mip < desc.nMipLevels; ++mip)
            {
                const size_t idx = static_cast<size_t>(layer) * desc.nMipLevels + mip;
                const uint32 mw = (std::max)(1u, desc.nWidth >> mip);
                const uint32 mh = (std::max)(1u, desc.nHeight >> mip);
                const size_t blocksX = (static_cast<size_t>(mw) + blockExtent - 1) / blockExtent;
                const size_t blocksY = (static_cast<size_t>(mh) + blockExtent - 1) / blockExtent;
                const size_t tightRow = blocksX * blockBytes;
                const auto& sub = subresources[idx];
                uint8* dst = static_cast<uint8*>(staging->mapped) + offsets[idx];
                const uint8* src = static_cast<const uint8*>(sub.pixels);
                if (compressed)
                {
                    std::memcpy(dst, src, tightRow * blocksY);
                }
                else
                {
                    for (uint32 y = 0; y < mh; ++y)
                        std::memcpy(dst + y * tightRow, src + static_cast<size_t>(y) * sub.rowPitch, tightRow);
                }
                copies[idx] = {};
                copies[idx].bufferOffset = offsets[idx];
                copies[idx].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1};
                copies[idx].imageExtent = {mw, mh, 1};
            }
        }

        Upload([&](VkCommandBuffer command) {
            ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, desc.nDepth);
            vkCmdCopyBufferToImage(command, staging->buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                static_cast<uint32>(copies.size()), copies.data());
            ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, desc.nDepth);
        });
        image->SetAllLayouts(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return std::make_unique<TextureVulkan>(desc, Texture::TP_2D_ARRAY, std::move(image));
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan 2D array texture upload: %s", e.what());
        return {};
    }
}

std::unique_ptr<Texture> RenderDeviceVulkan::CreateUploadTexture(const Texture::Desc& desc)
{
    if (failed_ || !desc.nWidth || !desc.nHeight || !desc.nMipLevels || desc.nDepth!=1 ||
        desc.bMultiSample || !desc.bDynamic || desc.nUsage!=Surface::USAGE_DEFAULT ||
        desc.nWidth>maxTargetExtent_.width || desc.nHeight>maxTargetExtent_.height ||
        (desc.nFormat!=Surface::FMT_R8G8B8A8 && desc.nFormat!=Surface::FMT_A16B16G16R16F &&
         desc.nFormat!=Surface::FMT_A32B32G32R32F))
        return {};
    uint32 levels=1;
    for (auto edge=(std::max)(desc.nWidth,desc.nHeight);edge>1;edge>>=1) ++levels;
    if (desc.nMipLevels>levels || !SupportsTextureFormat(desc.nFormat)) return {};
    try
    {
        auto image=AllocateImage({desc.nWidth,desc.nHeight},MapVulkanFormat(desc.nFormat),
            VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT,desc.nMipLevels);
        return std::make_unique<TextureVulkan>(desc,Texture::TP_2D,std::move(image));
    }
    catch (const std::exception&) {return {};}
}

bool RenderDeviceVulkan::UploadTextureRows(Texture& texture,uint32 mip,uint32 first,uint32 rows,
                                           const Texture::InitialData& data)
{
    auto* target=dynamic_cast<TextureVulkan*>(&texture);
    const auto& desc=texture.GetDesc();
    if (failed_ || !target || !target->storage || target->storage->device!=device_ ||
        !(target->storage->usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT) || !desc.bDynamic ||
        texture.GetType()!=Texture::TP_2D || mip>=desc.nMipLevels || !data.pixels || !rows ||
        Surface::IsCompressed(desc.nFormat)) return false;
    const uint32 w=(std::max)(1u,desc.nWidth>>mip), h=(std::max)(1u,desc.nHeight>>mip);
    if (first>=h || rows>h-first || data.rowPitch!=w*Surface::GetStride(desc.nFormat) ||
        data.size!=size_t(rows)*data.rowPitch) return false;
    try
    {
        auto staging=AllocateBuffer(data.size,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,HostMemory);
        std::memcpy(staging->mapped,data.pixels,data.size);
        BeginFrame();
        EndOutputPass();
        streamingUploads_.push_back(std::move(staging));
        sampledTargets_.push_back(target->storage);
        auto& image=*target->storage;
        TransitionTargetMip(frame_,image,mip,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,mip,0,1};
        copy.imageOffset.y=int32_t(first);
        copy.imageExtent={w,rows,1};
        vkCmdCopyBufferToImage(frame_,streamingUploads_.back()->buffer,image.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
        TransitionTargetMip(frame_,image,mip,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return true;
    }
    catch (const std::exception&) {return false;}
}

bool RenderDeviceVulkan::UpdateTexture2D(Texture& texture, uint mipLevel, const Texture::InitialData& data)
{
    const Texture::Desc& desc = texture.GetDesc();
    auto* uploaded = dynamic_cast<TextureVulkan*>(&texture);
    if (failed_ || !uploaded || !uploaded->storage || uploaded->storage->device != device_ ||
        uploaded->GetType() != Texture::TP_2D || !desc.bDynamic ||
        !data.pixels || mipLevel >= desc.nMipLevels || !outputStack_.empty())
        return false;

    const bool compressed = Surface::IsCompressed(desc.nFormat);
    const uint32 blockExtent = Surface::GetBlockExtent(desc.nFormat);
    const uint32 blockBytes = Surface::GetBlockBytes(desc.nFormat);
    const uint32 mw = (std::max)(1u, desc.nWidth >> mipLevel);
    const uint32 mh = (std::max)(1u, desc.nHeight >> mipLevel);
    const size_t blocksX = (static_cast<size_t>(mw) + blockExtent - 1) / blockExtent;
    const size_t blocksY = (static_cast<size_t>(mh) + blockExtent - 1) / blockExtent;
    const size_t tightRow = blocksX * blockBytes;
    const size_t mipBytes = tightRow * blocksY;
    if (compressed)
    {
        if (data.size < mipBytes)
            return false;
    }
    else
    {
        if (data.rowPitch < tightRow || data.size < tightRow ||
            (data.size - tightRow) / data.rowPitch < mh - 1)
            return false;
    }

    if (recording_ && !FinishFrame())
        return false;

    try
    {
        auto staging = AllocateBuffer(mipBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, HostMemory);
        uint8* dst = static_cast<uint8*>(staging->mapped);
        const uint8* src = static_cast<const uint8*>(data.pixels);
        if (compressed)
        {
            std::memcpy(dst, src, mipBytes);
        }
        else
        {
            for (uint32 y = 0; y < mh; ++y)
                std::memcpy(dst + y * tightRow, src + static_cast<size_t>(y) * data.rowPitch, tightRow);
        }

        ImageStorage& img = *uploaded->storage;
        Upload([&](VkCommandBuffer command) {
            TransitionTargetMip(command, img, mipLevel, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mipLevel, 0, 1};
            copy.imageExtent = {mw, mh, 1};
            vkCmdCopyBufferToImage(command, staging->buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            TransitionTargetMip(command, img, mipLevel, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        });
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan UpdateTexture2D: %s", e.what());
        return false;
    }
}

std::unique_ptr<Texture> RenderDeviceVulkan::CreateTextureCube(const Texture::Desc& desc,
    const Texture::InitialData* subresources, size_t subresourceCount)
{
    if (!subresources || !desc.nWidth || desc.nWidth != desc.nHeight || !desc.nMipLevels ||
        subresourceCount != static_cast<size_t>(6) * desc.nMipLevels)
        return {};
    VkFormat format = MapVulkanFormat(desc.nFormat);
    if (format == VK_FORMAT_UNDEFINED)
        return {};
    try
    {
        bool convertToHalf = false;
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(physical_, format, &props);
        if (format == VK_FORMAT_R32G32B32A32_SFLOAT &&
            !(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
        {
            format = VK_FORMAT_R16G16B16A16_SFLOAT;
            convertToHalf = true;
            GLog->Info("Vulkan cubemap: converting RGBA32F to RGBA16F for linear filtering.");
        }
        const uint32 dstPixelBytes = BytesPerPixelVulkan(format);
        const uint32 srcPixelBytes = Surface::GetStride(desc.nFormat);
        if (!dstPixelBytes || !srcPixelBytes)
            return {};

        VkDeviceSize totalStagingSize = 0;
        std::vector<VkDeviceSize> offsets(subresourceCount);
        for (uint32 face = 0; face < 6; ++face)
        {
            for (uint32 mip = 0; mip < desc.nMipLevels; ++mip)
            {
                const size_t idx = static_cast<size_t>(mip) + static_cast<size_t>(face) * desc.nMipLevels;
                const uint32 edge = (std::max)(1u, desc.nWidth >> mip);
                const size_t srcRow = static_cast<size_t>(edge) * srcPixelBytes;
                const auto& sub = subresources[idx];
                if (!sub.pixels || sub.rowPitch < srcRow || sub.size < srcRow ||
                    (sub.size - srcRow) / sub.rowPitch < edge - 1)
                    return {};
                totalStagingSize = (totalStagingSize + 15u) & ~VkDeviceSize{15u};
                offsets[idx] = totalStagingSize;
                totalStagingSize += static_cast<VkDeviceSize>(edge) * edge * dstPixelBytes;
            }
        }

        auto image = AllocateImage({desc.nWidth, desc.nHeight}, format,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, 6,
            VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, VK_IMAGE_VIEW_TYPE_CUBE);
        auto staging = AllocateBuffer(totalStagingSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, HostMemory);
        std::vector<VkBufferImageCopy> copies;
        copies.reserve(subresourceCount);
        for (uint32 face = 0; face < 6; ++face)
        {
            for (uint32 mip = 0; mip < desc.nMipLevels; ++mip)
            {
                const size_t idx = static_cast<size_t>(mip) + static_cast<size_t>(face) * desc.nMipLevels;
                const uint32 edge = (std::max)(1u, desc.nWidth >> mip);
                const auto& sub = subresources[idx];
                auto* dstBase = static_cast<uint8*>(staging->mapped) + offsets[idx];
                const auto* srcBase = static_cast<const uint8*>(sub.pixels);
                if (convertToHalf)
                {
                    for (uint32 y = 0; y < edge; ++y)
                    {
                        const auto* srcFloats = reinterpret_cast<const float*>(srcBase + static_cast<size_t>(y) * sub.rowPitch);
                        auto* dstHalves = reinterpret_cast<uint16*>(dstBase + static_cast<size_t>(y) * edge * 8);
                        for (uint32 i = 0; i < edge * 4; ++i)
                            dstHalves[i] = FloatToHalf(srcFloats[i]);
                    }
                }
                else
                {
                    const size_t dstRow = static_cast<size_t>(edge) * dstPixelBytes;
                    for (uint32 y = 0; y < edge; ++y)
                        std::memcpy(dstBase + static_cast<size_t>(y) * dstRow,
                            srcBase + static_cast<size_t>(y) * sub.rowPitch, dstRow);
                }
                VkBufferImageCopy copy{};
                copy.bufferOffset = offsets[idx];
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, face, 1};
                copy.imageExtent = {edge, edge, 1};
                copies.push_back(copy);
            }
        }

        Upload([&](VkCommandBuffer command) {
            ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, 6);
            vkCmdCopyBufferToImage(command, staging->buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                static_cast<uint32>(copies.size()), copies.data());
            ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, 6);
        });
        image->SetAllLayouts(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return std::make_unique<TextureVulkan>(desc, Texture::TP_CUBE, std::move(image));
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan cubemap upload: %s", e.what());
        return {};
    }
}

Texture* RenderDeviceVulkan::CreateTexture(File* file)
{
    if (!file)
        return nullptr;
    const auto size = file->Size();
    if (!size || size > static_cast<size_t>((std::numeric_limits<int>::max)()))
        return nullptr;
    vector<uint8> bytes(size);
    if (!file->Read(bytes.data(), static_cast<int>(size)))
        return nullptr;
    int width = 0, height = 0, channels = 0;
    const std::unique_ptr<uint8, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(bytes.data(), static_cast<int>(size), &width, &height, &channels, STBI_rgb_alpha),
        &stbi_image_free);
    if (!pixels || width <= 0 || height <= 0)
        return nullptr;
    Texture::Desc desc{};
    desc.nWidth = static_cast<uint>(width);
    desc.nHeight = static_cast<uint>(height);
    desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_R8G8B8A8;
    const uint rowPitch = desc.nWidth * 4;
    return CreateTexture2D(desc, {pixels.get(), static_cast<size_t>(rowPitch) * desc.nHeight, rowPitch}).release();
}

bool RenderDeviceVulkan::ReadTextureMip(const Texture& texture, uint32 mip, void* destination, size_t byteSize)
{
    if (failed_ || !destination || !byteSize || !outputStack_.empty())
        return false;
    ImageStorage* image = nullptr;
    if (const auto* uploaded = dynamic_cast<const TextureVulkan*>(&texture))
        image = uploaded->storage.get();
    else if (const auto* target = dynamic_cast<const RenderTargetVulkan*>(&texture))
        image = target->storage.get();
    if (!image || image->device != device_ || !(image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        image->arrayLayers != 1 || mip >= image->mipLevels)
        return false;
    const uint32 width = (std::max)(1u, image->extent.width >> mip);
    const uint32 height = (std::max)(1u, image->extent.height >> mip);
    const uint32 pixelBytes = BytesPerPixelVulkan(image->format);
    if (!pixelBytes)
        return false;
    const size_t totalBytes = static_cast<size_t>(width) * height * pixelBytes;
    if (byteSize < totalBytes)
        return false;
    try
    {
        auto staging = AllocateBuffer(totalBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, HostMemory);
        const auto recordCopy = [&](VkCommandBuffer command) {
            TransitionTargetMip(command, *image, mip, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {image->aspect, mip, 0, 1};
            copy.imageExtent = {width, height, 1};
            vkCmdCopyImageToBuffer(command, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                staging->buffer, 1, &copy);
            VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.buffer = staging->buffer;
            barrier.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                0, nullptr, 1, &barrier, 0, nullptr);
            if (image->usage & VK_IMAGE_USAGE_SAMPLED_BIT)
                TransitionTargetMip(command, *image, mip, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        };
        if (recording_)
        {
            EndOutputPass();
            recordCopy(frame_);
            Submit();
        }
        else
            Upload(recordCopy);
        std::memcpy(destination, staging->mapped, totalBytes);
        return true;
    }
    catch (const std::exception& e)
    {
        failed_ = true;
        GLog->Error("Vulkan ReadTexture2D: %s", e.what());
        return false;
    }
}

std::unique_ptr<Texture> RenderDeviceVulkan::CreateComputeTexture(const Texture::Desc& desc)
{
    if (!supportsCompute_ || failed_ || !desc.nWidth || !desc.nHeight || desc.nDepth != 1 ||
        desc.nWidth > maxTargetExtent_.width || desc.nHeight > maxTargetExtent_.height ||
        desc.bDynamic || desc.bMultiSample || desc.nUsage != Surface::USAGE_DEFAULT ||
        (desc.nFormat != Surface::FMT_R8G8B8A8 && desc.nFormat != Surface::FMT_A16B16G16R16F &&
            desc.nFormat != Surface::FMT_R32F &&
            !(extendedStorage_ && desc.nFormat == Surface::FMT_R16F)))
        return {};
    uint32 maxMips = 1;
    uint32 maxDim = (std::max)(desc.nWidth, desc.nHeight);
    while (maxDim > 1)
    {
        maxDim >>= 1;
        ++maxMips;
    }
    const uint32 finalMips = desc.nMipLevels == 0 ? maxMips : desc.nMipLevels;
    if (finalMips == 0 || finalMips > maxMips || finalMips > 16)
        return {};

    const auto format = MapVulkanFormat(desc.nFormat);
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(physical_, format, &properties);
    VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if (desc.nFormat != Surface::FMT_R32F && desc.nFormat != Surface::FMT_R16F)
        required |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((properties.optimalTilingFeatures & required) != required)
        return {};
    try
    {
        auto storage = AllocateImage({desc.nWidth, desc.nHeight}, format,
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, finalMips);
        Texture::Desc outDesc = desc;
        outDesc.nMipLevels = finalMips;
        return std::make_unique<TextureVulkan>(outDesc, Texture::TP_2D, std::move(storage));
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan compute texture: %s", e.what());
        return {};
    }
}

std::unique_ptr<GPUBuffer> RenderDeviceVulkan::CreateBuffer(const GPUBufferDesc& desc, const void* initial)
{
    if (!desc.byteSize || !desc.bindFlags)
        return {};
    try
    {
        auto result = std::make_unique<BufferVulkan>(desc);
        if (desc.bindFlags == GPU_BUFFER_BIND_CONSTANT)
        {
            if (desc.byteSize > maxUniformRange_) return {};
            result->uniformBytes.resize(desc.byteSize);
            if (initial) std::memcpy(result->uniformBytes.data(), initial, desc.byteSize);
        }
        else
        {
            if (desc.bindFlags & GPU_BUFFER_BIND_CONSTANT)
                return {};
            VkBufferUsageFlags usage = 0;
            const bool needsSrv = (desc.bindFlags & GPU_BUFFER_BIND_SHADER_RESOURCE) != 0;
            const bool needsUav = (desc.bindFlags & GPU_BUFFER_BIND_UNORDERED_ACCESS) != 0;
            const bool needsIndirect = (desc.bindFlags & GPU_BUFFER_BIND_INDIRECT_ARGS) != 0;
            if (desc.bindFlags & GPU_BUFFER_BIND_VERTEX)
                usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            if (desc.bindFlags & GPU_BUFFER_BIND_INDEX)
                usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
            if (needsIndirect)
            {
                if (desc.byteSize < sizeof(DrawIndexedIndirectArgs) || (desc.byteSize % 4) != 0)
                    return {};
                usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            }
#if GA_VULKAN_RAY_TRACING
            if (supportsRayTracing_ && (desc.bindFlags & (GPU_BUFFER_BIND_VERTEX | GPU_BUFFER_BIND_INDEX)) != 0)
                usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
#endif
            if (needsSrv || needsUav)
            {
                const bool raw = desc.viewType == GPUBufferViewType::Raw && desc.byteSize % 4 == 0;
                const bool structured = desc.viewType == GPUBufferViewType::Structured && desc.elementStride &&
                    desc.elementStride % 4 == 0 && desc.byteSize % desc.elementStride == 0 &&
                    !(desc.bindFlags & (GPU_BUFFER_BIND_VERTEX | GPU_BUFFER_BIND_INDEX));
                if ((!raw && !structured) || desc.byteSize > maxStorageRange_ ||
                    (desc.usage == GPUBufferUsage::Immutable && (!initial || needsUav)) ||
                    (needsUav && desc.usage != GPUBufferUsage::Default))
                    return {};
                usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            }
            if (desc.usage == GPUBufferUsage::Immutable && !initial)
                return {};
            if (!usage) return {};
            if (desc.deviceLocal && (initial || desc.usage != GPUBufferUsage::Default))
                return {};
            result->storage = AllocateBuffer(desc.byteSize,
                usage | (desc.deviceLocal ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : 0),
                desc.deviceLocal ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : HostMemory);
            if (initial) std::memcpy(result->storage->mapped, initial, desc.byteSize);
        }
        return result;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan buffer creation: %s", e.what());
        return {};
    }
}

bool RenderDeviceVulkan::UpdateBuffer(GPUBuffer& buffer, const void* bytes, size_t size)
{
    auto* native = dynamic_cast<BufferVulkan*>(&buffer);
    if (!native || !bytes || !size || size != native->GetDesc().byteSize)
        return false;
    if (!native->uniformBytes.empty())
        std::memcpy(native->uniformBytes.data(), bytes, size);
    else if (native->storage && native->storage->mapped && native->storage->device == device_ &&
        (native->GetDesc().usage == GPUBufferUsage::Dynamic || native->GetDesc().usage == GPUBufferUsage::Default))
        std::memcpy(native->storage->mapped, bytes, size);
    else
        return false;
    Profiler::Get().RecordBufferUpdate(size);
    return true;
}

bool RenderDeviceVulkan::ReadBuffer(const GPUBuffer& buffer, void* destination, size_t size)
{
    const auto* native = dynamic_cast<const BufferVulkan*>(&buffer);
    if (failed_ || !native || !native->storage || native->storage->device != device_ ||
        !destination || !size || size > native->GetDesc().byteSize)
        return false;
    if (native->GetDesc().deviceLocal)
    {
        if (!FinishFrame())
            return false;
        try
        {
            auto staging = AllocateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, HostMemory);
            Upload([&](VkCommandBuffer command) {
                VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
                const VkBufferCopy copy{0, 0, size};
                vkCmdCopyBuffer(command, native->storage->buffer, staging->buffer, 1, &copy);
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                    0, 1, &barrier, 0, nullptr, 0, nullptr);
            });
            std::memcpy(destination, staging->mapped, size);
            return true;
        }
        catch (const std::exception& e)
        {
            GLog->Error("Vulkan buffer readback: %s", e.what());
            return false;
        }
    }
    bool pendingWrite = recording_ && (native->GetDesc().bindFlags & GPU_BUFFER_BIND_UNORDERED_ACCESS);
    // Submit waits for its fence. The other culling stats slot is already host-visible
    // unless this command buffer wrote it. Exact readbacks still flush current work.
    if (IsMobileRender()) pendingWrite = pendingWrite && native->lastComputeWrite == recordingSerial_;
    if (pendingWrite)
    {
        if (!FinishFrame())
            return false;
    }
    std::memcpy(destination, native->storage->mapped, size);
    return true;
}

CGPUGeometryBuffer* RenderDeviceVulkan::CreateGeometryBuffer(const CGeometry* geometry, CVertexFactory* factory)
{
    return CreateGeometryBuffer(geometry, factory, GeometryBufferDesc{false, false}).release();
}

std::unique_ptr<CGPUGeometryBuffer> RenderDeviceVulkan::CreateGeometryBuffer(const CGeometry* geometry,
    CVertexFactory* factory, const GeometryBufferDesc& layout)
{
    if (!geometry || !factory)
        return {};
    vector<int8> vertices, indices;
    geometry->PrepareVertexData(vertices, factory->mVertexLayouts);
    geometry->PrepareIndexData(indices);
    const auto stride = geometry->GetIndexStride();
    if (vertices.empty() || vertices.size() > UINT32_MAX || indices.size() > UINT32_MAX ||
        (!indices.empty() && stride != 2 && stride != 4))
        return {};
    auto result = std::make_unique<GeometryVulkan>();
    GPUBufferDesc vertexDesc{};
    vertexDesc.byteSize = static_cast<uint32>(vertices.size());
    vertexDesc.elementStride = factory->GetStride();
    vertexDesc.usage = layout.writableVertices ? GPUBufferUsage::Default : GPUBufferUsage::Immutable;
    vertexDesc.bindFlags = GPU_BUFFER_BIND_VERTEX |
        (layout.writableVertices ? GPU_BUFFER_BIND_UNORDERED_ACCESS : GPU_BUFFER_BIND_NONE);
    vertexDesc.viewType = layout.writableVertices ? GPUBufferViewType::Raw : GPUBufferViewType::None;
    result->vertices = CreateBuffer(vertexDesc, vertices.data());
    if (!result->vertices)
        return {};
    result->vertexCount = static_cast<uint32>(vertices.size() / factory->GetStride());
    if (!indices.empty())
    {
        result->indices = CreateBuffer({static_cast<uint32>(indices.size()), stride,
            GPUBufferUsage::Immutable, GPU_BUFFER_BIND_INDEX}, indices.data());
        if (!result->indices)
            return {};
        result->indexCount = static_cast<uint32>(indices.size() / stride);
        result->indexType = stride == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    }
    return result;
}

std::unique_ptr<GPUShaderObject> RenderDeviceVulkan::CreateShaderStage(ShaderStage stage, const std::string& label,
    const void* bytes, size_t size)
{
    try
    {
        if (!bytes || !size || size % sizeof(uint32)) return {};
        auto shader = std::make_unique<ShaderVulkan>(lifetime_);
        shader->stage = stage;
        shader->reflection = ReflectVulkanShader(bytes, size, stage);
        shader->serial = ++shaderSerial_;
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        std::vector<uint32> words(size / sizeof(uint32));
        std::memcpy(words.data(), bytes, size);
        info.codeSize = size;
        info.pCode = words.data();
        Check(vkCreateShaderModule(device_, &info, nullptr, &shader->module), "vkCreateShaderModule");
        return shader;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan shader %s: %s", label.c_str(), e.what());
        return {};
    }
}

bool RenderDeviceVulkan::PrepareShaderLayout(const CVertexFactory& factory, const GPUShaderObject& shader)
{
    try
    {
        const auto* vertex = dynamic_cast<const ShaderVulkan*>(&shader);
        return vertex && vertex->stage == ShaderStage::Vertex && DescribeVertex(factory, *vertex).stride != 0;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan vertex input: %s", e.what());
        return false;
    }
}

VkSampler RenderDeviceVulkan::GetSampler(const SamplerDesc& desc)
{
    const auto found = std::find_if(samplers_.begin(), samplers_.end(), [&](const auto& item) { return item.first == desc; });
    if (found != samplers_.end()) return found->second;
    const auto address = [](TextureAddress mode) {
        return mode == TextureAddress::Clamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    };
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.minFilter = info.magFilter = desc.filter == TextureFilter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = desc.filter == TextureFilter::Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = address(desc.addressU);
    info.addressModeV = address(desc.addressV);
    info.addressModeW = address(desc.addressW);
    info.minLod = 0.0f;
    info.maxLod = VK_LOD_CLAMP_NONE;
    if (desc.maxAnisotropy > 1 && supportsAnisotropy_)
    {
        info.anisotropyEnable = VK_TRUE;
        info.maxAnisotropy = (std::min)(static_cast<float>(desc.maxAnisotropy), maxSamplerAnisotropy_);
    }
    else
    {
        info.anisotropyEnable = VK_FALSE;
        info.maxAnisotropy = 1.0f;
    }
    VkSampler sampler = VK_NULL_HANDLE;
    Check(vkCreateSampler(device_, &info, nullptr, &sampler), "vkCreateSampler");
    samplers_.emplace_back(desc, sampler);
    return sampler;
}

RenderStateObject* RenderDeviceVulkan::CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend,
    BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable)
{
    auto state = std::make_unique<RenderStateVulkan>();
    state->kind = RenderStateVulkan::Kind::Blend;
    state->blend = {BlendEnable, SrcBlend, DestBlend, op, WriteMask, AlphaToCoverageEnable};
    return state.release();
}

void RenderDeviceVulkan::BindBlendState(RenderStateObject* handle, const Color& BlendFactor)
{
    if (const auto* state = dynamic_cast<const RenderStateVulkan*>(handle);
        state && state->kind == RenderStateVulkan::Kind::Blend)
        SetBlendState(state->blend, BlendFactor);
}

RenderStateObject* RenderDeviceVulkan::CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode,
    FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable)
{
    if (fillMode == FillMode::WireFrame && !supportsFillModeNonSolid_)
        return nullptr;
    auto state = std::make_unique<RenderStateVulkan>();
    state->kind = RenderStateVulkan::Kind::Rasterizer;
    state->raster = {FrontCounterClockwise, cullMode, fillMode, DepthBias, SlopeScaledDepthBias, AntialiasedLineEnable};
    return state.release();
}

void RenderDeviceVulkan::BindRasterizerState(RenderStateObject* handle)
{
    if (const auto* state = dynamic_cast<const RenderStateVulkan*>(handle);
        state && state->kind == RenderStateVulkan::Kind::Rasterizer)
        SetRasterizerState(state->raster);
}

} // namespace VulkanDetail
} // namespace Aurora
