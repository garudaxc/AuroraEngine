#pragma once

#include "IngestTypes.h"
#include "Resource/Texture.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Aurora::Ingest
{

enum class TextureKind
{
    AlbedoSrgb = 0,
    NormalUnorm,
    OrmUnorm,
    EmissiveSrgb,
    HeightUnorm,
};

struct MipGenOptions
{
    bool isSrgb = false;
    bool isNormal = false;
    bool preserveAlphaCoverage = false;
    float alphaCutoff = 0.5f;
};

struct CompressedTextureStats
{
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t mipLevels = 0;
    Surface::Format format = Surface::FMT_NULL;
    std::uint64_t rawRgba8MipBytes = 0;
    std::uint64_t compressedMipBytes = 0;
};

// Resizes RGBA8 image using linear-space filtering when isSrgb=true, or unit-normal filtering when isNormal=true.
SourceImage ResizeImage(const SourceImage& src, int dstWidth, int dstHeight, bool isSrgb, bool isNormal);

// Clamps dimensions to <= maxDim (preserving aspect) and aligns dims >= 4 to multiples of 4.
SourceImage FitAndAlignImage(const SourceImage& src, std::uint32_t maxDim, bool isSrgb, bool isNormal);

// Builds a full mip chain down to 1x1 with linear color filtering, normal re-normalization, or alpha-coverage preservation.
std::vector<SourceImage> GenerateMipChain(const SourceImage& base, const MipGenOptions& opts);

// Computes fraction of pixels with alpha/255 >= cutoff.
float ComputeAlphaCoverage(const SourceImage& img, float alphaCutoff);

// Packs standalone AO/Roughness/Metallic or pre-packed ORM into unified R=AO, G=Roughness, B=Metallic RGBA8 image.
SourceImage BuildPackedOrmImage(const SourceMaterial& mat, std::uint32_t maxDim);

// Merges standalone opacity (if present) into albedo alpha channel.
SourceImage BuildAlbedoWithOpacity(const SourceMaterial& mat, std::uint32_t maxDim, bool& outHasNonOpaqueAlpha);

// Converts DirectX (+Y down) tangent normal map to OpenGL/Aurora (+Y up) when needed and normalizes.
SourceImage BuildStandardNormalImage(const SourceMaterial& mat, NormalConvention convention, std::uint32_t maxDim);

// Computes linear average albedo (ignoring alpha < cutoff when masked) and average roughness.
void ComputeMaterialColorMetrics(const SourceMaterial& mat, const SourceImage* preparedAlbedo,
    const SourceImage* preparedOrm, std::array<float, 3>& outAvgAlbedoLinear, float& outAvgRoughness);

// Encodes a pre-generated mip chain into an uncompressed KTX2 byte buffer compatible with Aurora::LoadKtx2Texture.
bool EncodeKtx2FromMipChain(const std::vector<SourceImage>& mips, Surface::Format format,
    std::uint32_t workerThreads, std::vector<std::uint8_t>& outBytes, CompressedTextureStats& outStats,
    std::string& error);

// Convenience entry: generates mips, compresses with builtin bc7enc/rgbcx (or external hook), and writes KTX2 to disk.
bool CompressAndWriteKtx2(const SourceImage& image, TextureKind kind, bool hasAlphaMask, float alphaCutoff,
    CompressionProfile profile, TextureEncoderBackend backend, const std::filesystem::path& externalEncoderPath,
    std::uint32_t workerThreads, const std::filesystem::path& outPath, CompressedTextureStats& outStats,
    std::string& error);

} // namespace Aurora::Ingest
