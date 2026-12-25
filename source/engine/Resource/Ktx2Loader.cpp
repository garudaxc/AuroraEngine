#include "Core/stdheader.h"
#include "Resource/Ktx2Loader.h"
#include "Render/Renderer.h"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace Aurora
{
namespace
{

constexpr uint8_t Ktx2Magic[12] = {
    0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A
};

// Subset of VkFormat constants from the Vulkan specification (header-independent).
constexpr uint32_t VkFmtR8G8B8A8Unorm = 37;
constexpr uint32_t VkFmtR8G8B8A8Srgb = 43;
constexpr uint32_t VkFmtR16G16Sfloat = 83;
constexpr uint32_t VkFmtR16G16B16A16Sfloat = 97;
constexpr uint32_t VkFmtBc1RgbUnormBlock = 131;
constexpr uint32_t VkFmtBc1RgbSrgbBlock = 132;
constexpr uint32_t VkFmtBc1RgbaUnormBlock = 133;
constexpr uint32_t VkFmtBc1RgbaSrgbBlock = 134;
constexpr uint32_t VkFmtBc4UnormBlock = 139;
constexpr uint32_t VkFmtBc5UnormBlock = 141;
constexpr uint32_t VkFmtBc7UnormBlock = 145;
constexpr uint32_t VkFmtBc7SrgbBlock = 146;
constexpr uint32_t VkFmtAstc4x4UnormBlock = 157;
constexpr uint32_t VkFmtAstc4x4SrgbBlock = 158;
constexpr uint32_t VkFmtAstc6x6UnormBlock = 165;
constexpr uint32_t VkFmtAstc6x6SrgbBlock = 166;

uint32_t ReadU32(const uint8_t* p)
{
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint64_t ReadU64(const uint8_t* p)
{
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

Surface::Format MapKtx2VkFormat(uint32_t vkFormat)
{
    switch (vkFormat)
    {
    case VkFmtR8G8B8A8Unorm: return Surface::FMT_R8G8B8A8;
    case VkFmtR8G8B8A8Srgb: return Surface::FMT_R8G8B8A8_SRGB;
    case VkFmtR16G16Sfloat: return Surface::FMT_R16G16F;
    case VkFmtR16G16B16A16Sfloat: return Surface::FMT_A16B16G16R16F;
    case VkFmtAstc4x4UnormBlock: return Surface::FMT_ASTC_4x4_UNORM;
    case VkFmtAstc4x4SrgbBlock: return Surface::FMT_ASTC_4x4_SRGB;
    case VkFmtAstc6x6UnormBlock: return Surface::FMT_ASTC_6x6_UNORM;
    case VkFmtAstc6x6SrgbBlock: return Surface::FMT_ASTC_6x6_SRGB;
    case VkFmtBc1RgbUnormBlock:
    case VkFmtBc1RgbaUnormBlock: return Surface::FMT_BC1_UNORM;
    case VkFmtBc1RgbSrgbBlock:
    case VkFmtBc1RgbaSrgbBlock: return Surface::FMT_BC1_SRGB;
    case VkFmtBc4UnormBlock: return Surface::FMT_BC4_UNORM;
    case VkFmtBc5UnormBlock: return Surface::FMT_BC5_UNORM;
    case VkFmtBc7UnormBlock: return Surface::FMT_BC7_UNORM;
    case VkFmtBc7SrgbBlock: return Surface::FMT_BC7_SRGB;
    default: return Surface::FMT_NULL;
    }
}

} // namespace

bool ParseKtx2Memory(const uint8_t* bytes, size_t byteCount, Ktx2ImageData& outImage, std::string& error)
{
    error.clear();
    outImage = {};

    // KTX2 fixed header is 80 bytes; each level index entry is 24 bytes (offset, length, uncompressedLength).
    if (!bytes || byteCount < 80)
    {
        error = "KTX2 buffer is too small.";
        return false;
    }
    if (std::memcmp(bytes, Ktx2Magic, sizeof(Ktx2Magic)) != 0)
    {
        error = "Invalid KTX2 file signature.";
        return false;
    }

    const uint32_t vkFormat = ReadU32(bytes + 12);
    const uint32_t pixelWidth = ReadU32(bytes + 20);
    const uint32_t pixelHeight = ReadU32(bytes + 24);
    const uint32_t pixelDepth = ReadU32(bytes + 28);
    const uint32_t layerCount = ReadU32(bytes + 32);
    const uint32_t faceCount = ReadU32(bytes + 36);
    const uint32_t levelCount = ReadU32(bytes + 40);
    const uint32_t supercompressionScheme = ReadU32(bytes + 44);

    if (pixelWidth == 0 || pixelHeight == 0)
    {
        error = "KTX2 image has zero dimensions.";
        return false;
    }
    if (pixelDepth > 1 || layerCount > 1 || faceCount != 1)
    {
        error = "Only 2D single-layer, single-face KTX2 textures are supported.";
        return false;
    }
    if (supercompressionScheme != 0)
    {
        error = "KTX2 supercompression scheme is not supported (expected uncompressed 0).";
        return false;
    }

    const Surface::Format format = MapKtx2VkFormat(vkFormat);
    if (format == Surface::FMT_NULL)
    {
        error = "Unsupported KTX2 VkFormat: " + std::to_string(vkFormat);
        return false;
    }

    const uint32_t actualLevels = levelCount == 0 ? 1u : levelCount;
    const size_t levelTableEnd = 80u + static_cast<size_t>(actualLevels) * 24u;
    if (levelTableEnd > byteCount)
    {
        error = "KTX2 level index table extends past end of file.";
        return false;
    }

    outImage.width = pixelWidth;
    outImage.height = pixelHeight;
    outImage.mipLevels = actualLevels;
    outImage.format = format;
    outImage.mips.resize(actualLevels);

    for (uint32_t level = 0; level < actualLevels; ++level)
    {
        const uint8_t* entry = bytes + 80u + static_cast<size_t>(level) * 24u;
        const uint64_t byteOffset = ReadU64(entry);
        const uint64_t levelBytes = ReadU64(entry + 8);
        const uint64_t uncompressedBytes = ReadU64(entry + 16);

        const uint32_t mw = (std::max)(1u, pixelWidth >> level);
        const uint32_t mh = (std::max)(1u, pixelHeight >> level);
        const size_t expectedSize = Surface::ComputeMipSize(format, mw, mh);

        if (byteOffset > byteCount || levelBytes > byteCount - byteOffset)
        {
            error = "KTX2 mip level data exceeds buffer size.";
            outImage = {};
            return false;
        }
        if (levelBytes < expectedSize || (uncompressedBytes != 0 && uncompressedBytes < expectedSize))
        {
            error = "KTX2 mip level data is smaller than expected for its format and dimensions.";
            outImage = {};
            return false;
        }
        outImage.mips[level].assign(bytes + byteOffset, bytes + byteOffset + expectedSize);
    }

    return true;
}

bool LoadKtx2File(const std::filesystem::path& path, Ktx2ImageData& outImage, std::string& error)
{
    error.clear();
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
    {
        error = "Could not open KTX2 file: " + path.u8string();
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size <= 0)
    {
        error = "KTX2 file is empty: " + path.u8string();
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size))
    {
        error = "Could not read KTX2 file: " + path.u8string();
        return false;
    }
    return ParseKtx2Memory(bytes.data(), bytes.size(), outImage, error);
}

std::unique_ptr<Texture> LoadKtx2Texture(const std::filesystem::path& path, std::string& error)
{
    if (!GRenderDevice)
    {
        error = "Render device is missing for KTX2 texture upload.";
        return {};
    }
    Ktx2ImageData data;
    if (!LoadKtx2File(path, data, error))
        return {};
    if (!GRenderDevice->SupportsTextureFormat(data.format))
    {
        error = "Active GPU does not support KTX2 texture format.";
        return {};
    }

    std::vector<Texture::InitialData> initial(data.mipLevels);
    const uint32_t blockExtent = Surface::GetBlockExtent(data.format);
    const uint32_t blockBytes = Surface::GetBlockBytes(data.format);
    for (uint32_t mip = 0; mip < data.mipLevels; ++mip)
    {
        const uint32_t mw = (std::max)(1u, data.width >> mip);
        const uint32_t blocksX = (mw + blockExtent - 1) / blockExtent;
        initial[mip].pixels = data.mips[mip].data();
        initial[mip].size = data.mips[mip].size();
        initial[mip].rowPitch = blocksX * blockBytes;
    }

    Texture::Desc desc{};
    desc.nWidth = data.width;
    desc.nHeight = data.height;
    desc.nDepth = 1;
    desc.nMipLevels = data.mipLevels;
    desc.nFormat = data.format;
    desc.nUsage = Surface::USAGE_DEFAULT;
    auto texture = GRenderDevice->CreateTexture2DMips(desc, initial.data(), initial.size(), false);
    if (!texture)
        error = "Failed to upload KTX2 texture to GPU: " + path.u8string();
    return texture;
}

} // namespace Aurora
