#include "Core/stdheader.h"
#include "Resource/TextureSource.h"
#include "Resource/AssetCatalog.h"
#include "Resource/Ktx2Loader.h"
#include "bc7enc_rdo/rgbcx.h"
#include "stb/stb_image.h"
#if defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
#include <zlib.h>
#else
#include "zip/zlib.h"
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>

namespace Aurora
{
namespace
{

std::once_flag gRgbcxDecodeInitOnce;

void EnsureRgbcxDecodeReady()
{
    std::call_once(gRgbcxDecodeInitOnce, []() {
        rgbcx::init(rgbcx::bc1_approx_mode::cBC1Ideal);
    });
}

std::string ToLowerAscii(std::string_view input)
{
    std::string out(input);
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

uint8_t ClampByte(float v)
{
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(clamped * 255.0f));
}

uint16_t ClampUnorm16(float v)
{
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<uint16_t>(std::lround(clamped * 65535.0f));
}

float SrgbByteToLinear(uint8_t b)
{
    const float c = static_cast<float>(b) / 255.0f;
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

uint8_t LinearToSrgbByte(float lin)
{
    const float c = std::clamp(lin, 0.0f, 1.0f);
    const float s = c <= 0.0031308f ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
    return ClampByte(s);
}

void NormalizeSplatPixel(float w0, float w1, float w2, float w3, uint8_t out[4])
{
    w0 = (std::max)(0.0f, w0);
    w1 = (std::max)(0.0f, w1);
    w2 = (std::max)(0.0f, w2);
    w3 = (std::max)(0.0f, w3);
    const float sum = w0 + w1 + w2 + w3;
    if (sum <= 1e-6f)
    {
        out[0] = 255;
        out[1] = out[2] = out[3] = 0;
        return;
    }
    const float inv = 255.0f / sum;
    int q[4] = {
        static_cast<int>(std::lround(w0 * inv)),
        static_cast<int>(std::lround(w1 * inv)),
        static_cast<int>(std::lround(w2 * inv)),
        static_cast<int>(std::lround(w3 * inv)),
    };
    int dominant = 0;
    for (int i = 1; i < 4; ++i)
    {
        if (q[i] > q[dominant])
            dominant = i;
    }
    const int total = q[0] + q[1] + q[2] + q[3];
    q[dominant] = std::clamp(q[dominant] + (255 - total), 0, 255);
    for (int i = 0; i < 4; ++i)
        out[i] = static_cast<uint8_t>(std::clamp(q[i], 0, 255));
}

void RenormalizeNormalRgba(float nx, float ny, float nz, uint8_t out[4])
{
    const float lenSq = nx * nx + ny * ny + nz * nz;
    if (lenSq > 1e-8f)
    {
        const float inv = 1.0f / std::sqrt(lenSq);
        nx *= inv;
        ny *= inv;
        nz *= inv;
    }
    else
    {
        nx = 0.0f;
        ny = 0.0f;
        nz = 1.0f;
    }
    out[0] = ClampByte(nx * 0.5f + 0.5f);
    out[1] = ClampByte(ny * 0.5f + 0.5f);
    out[2] = ClampByte(nz * 0.5f + 0.5f);
    out[3] = 255;
}

std::uint64_t Fnv1a64(std::string_view data)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : data)
    {
        hash ^= static_cast<std::uint64_t>(c);
        hash *= 1099511628211ull;
    }
    return hash;
}

std::string Hex64(std::uint64_t value)
{
    std::ostringstream oss;
    oss << std::hex << std::setfill('0') << std::setw(16) << value;
    return oss.str();
}

bool ReadFileBytes(const std::filesystem::path& path, std::vector<uint8_t>& outBytes, std::string& error)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
    {
        error = "Could not open texture file: " + path.u8string();
        return false;
    }
    const std::streamsize size = in.tellg();
    if (size <= 0)
    {
        error = "Texture file is empty: " + path.u8string();
        return false;
    }
    outBytes.resize(static_cast<size_t>(size));
    in.seekg(0, std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(outBytes.data()), size))
    {
        error = "Failed reading texture file: " + path.u8string();
        return false;
    }
    return true;
}

uint32 ReadBE32(const uint8_t* p)
{
    return (static_cast<uint32>(p[0]) << 24) |
        (static_cast<uint32>(p[1]) << 16) |
        (static_cast<uint32>(p[2]) << 8) |
        static_cast<uint32>(p[3]);
}

uint8_t PaethPredictor(int a, int b, int c)
{
    const int p = a + b - c;
    const int pa = std::abs(p - a);
    const int pb = std::abs(p - b);
    const int pc = std::abs(p - c);
    if (pa <= pb && pa <= pc) return static_cast<uint8_t>(a);
    if (pb <= pc) return static_cast<uint8_t>(b);
    return static_cast<uint8_t>(c);
}

// Decodes non-interlaced 16-bit PNG (grayscale/gray-alpha/RGB/RGBA) preserving full 16-bit precision in channel 0.
// Returns false (without error) when the file is not a 16-bit PNG so caller can fall back to stb_image.
bool TryDecodePng16Channel0(const std::vector<uint8_t>& bytes, uint32& outW, uint32& outH,
    std::vector<uint16_t>& outR16, bool& is16BitPng, std::string& error)
{
    is16BitPng = false;
    static constexpr uint8_t kPngSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (bytes.size() < 33 || std::memcmp(bytes.data(), kPngSig, 8) != 0)
        return false;

    uint32 width = 0, height = 0;
    uint8_t bitDepth = 0, colorType = 0, interlace = 0;
    std::vector<uint8_t> idat;

    size_t pos = 8;
    while (pos + 12 <= bytes.size())
    {
        const uint32 len = ReadBE32(bytes.data() + pos);
        const char* type = reinterpret_cast<const char*>(bytes.data() + pos + 4);
        if (pos + 12 + len > bytes.size())
            break;
        const uint8_t* chunkData = bytes.data() + pos + 8;
        if (std::memcmp(type, "IHDR", 4) == 0 && len >= 13)
        {
            width = ReadBE32(chunkData);
            height = ReadBE32(chunkData + 4);
            bitDepth = chunkData[8];
            colorType = chunkData[9];
            interlace = chunkData[12];
            if (bitDepth != 16)
                return false;
            is16BitPng = true;
        }
        else if (std::memcmp(type, "IDAT", 4) == 0 && len > 0)
        {
            idat.insert(idat.end(), chunkData, chunkData + len);
        }
        else if (std::memcmp(type, "IEND", 4) == 0)
        {
            break;
        }
        pos += 12 + len;
    }

    if (!is16BitPng)
        return false;
    if (interlace != 0 || width == 0 || height == 0 || width > 16384 || height > 16384 || idat.empty())
    {
        error = "Unsupported 16-bit PNG layout (interlaced or invalid dimensions).";
        return false;
    }

    uint32 channels = 0;
    if (colorType == 0) channels = 1;      // Grayscale
    else if (colorType == 2) channels = 3; // RGB
    else if (colorType == 4) channels = 2; // Gray + Alpha
    else if (colorType == 6) channels = 4; // RGBA
    else
    {
        error = "Unsupported 16-bit PNG color type.";
        return false;
    }

    const size_t bpp = static_cast<size_t>(channels) * 2u;
    const size_t stride = static_cast<size_t>(width) * bpp;
    const size_t rawExpected = static_cast<size_t>(height) * (stride + 1u);
    std::vector<uint8_t> raw(rawExpected);
    uLongf destLen = static_cast<uLongf>(rawExpected);
    if (uncompress(raw.data(), &destLen, idat.data(), static_cast<uLong>(idat.size())) != Z_OK ||
        destLen != rawExpected)
    {
        error = "Failed to inflate 16-bit PNG IDAT stream.";
        return false;
    }

    std::vector<uint8_t> prevRow(stride, 0);
    std::vector<uint8_t> curRow(stride, 0);
    outR16.resize(static_cast<size_t>(width) * height);

    for (uint32 y = 0; y < height; ++y)
    {
        const uint8_t* srcRow = raw.data() + static_cast<size_t>(y) * (stride + 1u);
        const uint8_t filter = srcRow[0];
        const uint8_t* src = srcRow + 1;
        for (size_t i = 0; i < stride; ++i)
        {
            const uint8_t a = i >= bpp ? curRow[i - bpp] : 0;
            const uint8_t b = prevRow[i];
            const uint8_t c = i >= bpp ? prevRow[i - bpp] : 0;
            uint8_t val = src[i];
            switch (filter)
            {
            case 0: break;
            case 1: val = static_cast<uint8_t>(val + a); break;
            case 2: val = static_cast<uint8_t>(val + b); break;
            case 3: val = static_cast<uint8_t>(val + ((static_cast<int>(a) + static_cast<int>(b)) >> 1)); break;
            case 4: val = static_cast<uint8_t>(val + PaethPredictor(a, b, c)); break;
            default:
                error = "Invalid PNG scanline filter type.";
                return false;
            }
            curRow[i] = val;
        }
        uint16_t* dst = outR16.data() + static_cast<size_t>(y) * width;
        for (uint32 x = 0; x < width; ++x)
        {
            const size_t off = static_cast<size_t>(x) * bpp;
            dst[x] = static_cast<uint16_t>((static_cast<uint16_t>(curRow[off]) << 8) | curRow[off + 1]);
        }
        std::swap(prevRow, curRow);
    }

    outW = width;
    outH = height;
    return true;
}

bool TryUnpackCompressedKtx2Mip0(const Ktx2ImageData& ktx, std::vector<uint8_t>& outRgba, std::string& error)
{
    if (ktx.mips.empty() || ktx.width == 0 || ktx.height == 0)
    {
        error = "KTX2 image has no mip 0 data.";
        return false;
    }
    const Surface::Format fmt = ktx.format;
    if (fmt != Surface::FMT_BC1_UNORM && fmt != Surface::FMT_BC1_SRGB &&
        fmt != Surface::FMT_BC4_UNORM && fmt != Surface::FMT_BC5_UNORM)
    {
        error = "KTX2 format cannot be unpacked on CPU for format/resolution transcoding; provide matching format or resolution >= target.";
        return false;
    }

    EnsureRgbcxDecodeReady();
    const uint32 blocksX = (ktx.width + 3u) / 4u;
    const uint32 blocksY = (ktx.height + 3u) / 4u;
    const uint32 blockBytes = Surface::GetBlockBytes(fmt);
    const auto& src = ktx.mips[0];
    if (src.size() < static_cast<size_t>(blocksX) * blocksY * blockBytes)
    {
        error = "KTX2 mip 0 payload is truncated.";
        return false;
    }

    outRgba.assign(static_cast<size_t>(ktx.width) * ktx.height * 4u, 255u);
    uint8_t blockPixels[64]{};
    for (uint32 by = 0; by < blocksY; ++by)
    {
        for (uint32 bx = 0; bx < blocksX; ++bx)
        {
            const uint8_t* blockPtr = src.data() + (static_cast<size_t>(by) * blocksX + bx) * blockBytes;
            std::memset(blockPixels, 255, sizeof(blockPixels));
            if (fmt == Surface::FMT_BC1_UNORM || fmt == Surface::FMT_BC1_SRGB)
            {
                rgbcx::unpack_bc1(blockPtr, blockPixels, true, rgbcx::bc1_approx_mode::cBC1Ideal);
            }
            else if (fmt == Surface::FMT_BC4_UNORM)
            {
                rgbcx::unpack_bc4(blockPtr, blockPixels, 4u);
                for (int p = 0; p < 16; ++p)
                {
                    const uint8_t v = blockPixels[p * 4];
                    blockPixels[p * 4 + 1] = v;
                    blockPixels[p * 4 + 2] = v;
                    blockPixels[p * 4 + 3] = 255;
                }
            }
            else if (fmt == Surface::FMT_BC5_UNORM)
            {
                rgbcx::unpack_bc5(blockPtr, blockPixels, 0u, 1u, 4u);
                for (int p = 0; p < 16; ++p)
                {
                    const float nx = (static_cast<float>(blockPixels[p * 4 + 0]) / 255.0f) * 2.0f - 1.0f;
                    const float ny = (static_cast<float>(blockPixels[p * 4 + 1]) / 255.0f) * 2.0f - 1.0f;
                    const float nz = std::sqrt((std::max)(0.0f, 1.0f - nx * nx - ny * ny));
                    blockPixels[p * 4 + 2] = ClampByte(nz * 0.5f + 0.5f);
                    blockPixels[p * 4 + 3] = 255;
                }
            }

            for (uint32 py = 0; py < 4; ++py)
            {
                const uint32 y = by * 4u + py;
                if (y >= ktx.height)
                    continue;
                for (uint32 px = 0; px < 4; ++px)
                {
                    const uint32 x = bx * 4u + px;
                    if (x >= ktx.width)
                        continue;
                    uint8_t* dst = outRgba.data() + (static_cast<size_t>(y) * ktx.width + x) * 4u;
                    const uint8_t* sp = blockPixels + (py * 4u + px) * 4u;
                    dst[0] = sp[0];
                    dst[1] = sp[1];
                    dst[2] = sp[2];
                    dst[3] = sp[3];
                }
            }
        }
    }
    return true;
}

bool TargetFormatIsSrgb(Surface::Format fmt, bool targetFlag)
{
    if (targetFlag)
        return true;
    return fmt == Surface::FMT_R8G8B8A8_SRGB ||
        fmt == Surface::FMT_BC7_SRGB ||
        fmt == Surface::FMT_BC1_SRGB ||
        fmt == Surface::FMT_ASTC_4x4_SRGB ||
        fmt == Surface::FMT_ASTC_6x6_SRGB;
}

} // namespace

// ============================================================================
// Shared Image Utilities
// ============================================================================

uint32 ComputeMipLevelCount(uint32 width, uint32 height)
{
    if (width == 0 || height == 0)
        return 0;
    uint32 levels = 1;
    uint32 dim = (std::max)(width, height);
    while (dim > 1)
    {
        dim >>= 1;
        ++levels;
    }
    return levels;
}

void ResizeRgba8Bilinear(const uint8_t* src, uint32 srcW, uint32 srcH,
    uint32 dstW, uint32 dstH,
    bool isSrgb, bool isNormalMap, bool isSplatWeights,
    std::vector<uint8_t>& outRgba)
{
    if (!src || srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0)
    {
        outRgba.clear();
        return;
    }
    if (srcW == dstW && srcH == dstH)
    {
        outRgba.assign(src, src + static_cast<size_t>(srcW) * srcH * 4u);
        return;
    }

    outRgba.resize(static_cast<size_t>(dstW) * dstH * 4u);
    const float scaleX = static_cast<float>(srcW) / static_cast<float>(dstW);
    const float scaleY = static_cast<float>(srcH) / static_cast<float>(dstH);

    for (uint32 y = 0; y < dstH; ++y)
    {
        const float sy = (static_cast<float>(y) + 0.5f) * scaleY - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, static_cast<int>(srcH) - 1);
        const int y1 = std::clamp(y0 + 1, 0, static_cast<int>(srcH) - 1);
        const float fy = std::clamp(sy - static_cast<float>(y0), 0.0f, 1.0f);

        for (uint32 x = 0; x < dstW; ++x)
        {
            const float sx = (static_cast<float>(x) + 0.5f) * scaleX - 0.5f;
            const int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, static_cast<int>(srcW) - 1);
            const int x1 = std::clamp(x0 + 1, 0, static_cast<int>(srcW) - 1);
            const float fx = std::clamp(sx - static_cast<float>(x0), 0.0f, 1.0f);

            const uint8_t* p00 = src + (static_cast<size_t>(y0) * srcW + x0) * 4u;
            const uint8_t* p10 = src + (static_cast<size_t>(y0) * srcW + x1) * 4u;
            const uint8_t* p01 = src + (static_cast<size_t>(y1) * srcW + x0) * 4u;
            const uint8_t* p11 = src + (static_cast<size_t>(y1) * srcW + x1) * 4u;

            const float w00 = (1.0f - fx) * (1.0f - fy);
            const float w10 = fx * (1.0f - fy);
            const float w01 = (1.0f - fx) * fy;
            const float w11 = fx * fy;

            uint8_t* dst = outRgba.data() + (static_cast<size_t>(y) * dstW + x) * 4u;
            if (isNormalMap)
            {
                const auto sampleN = [](const uint8_t* p, float& nx, float& ny, float& nz) {
                    nx = (static_cast<float>(p[0]) / 255.0f) * 2.0f - 1.0f;
                    ny = (static_cast<float>(p[1]) / 255.0f) * 2.0f - 1.0f;
                    nz = std::sqrt((std::max)(0.0f, 1.0f - nx * nx - ny * ny));
                };
                float n00x, n00y, n00z, n10x, n10y, n10z, n01x, n01y, n01z, n11x, n11y, n11z;
                sampleN(p00, n00x, n00y, n00z);
                sampleN(p10, n10x, n10y, n10z);
                sampleN(p01, n01x, n01y, n01z);
                sampleN(p11, n11x, n11y, n11z);
                RenormalizeNormalRgba(
                    n00x * w00 + n10x * w10 + n01x * w01 + n11x * w11,
                    n00y * w00 + n10y * w10 + n01y * w01 + n11y * w11,
                    n00z * w00 + n10z * w10 + n01z * w01 + n11z * w11,
                    dst);
            }
            else if (isSplatWeights)
            {
                float ch[4]{};
                for (int c = 0; c < 4; ++c)
                {
                    ch[c] = (static_cast<float>(p00[c]) * w00 + static_cast<float>(p10[c]) * w10 +
                        static_cast<float>(p01[c]) * w01 + static_cast<float>(p11[c]) * w11) / 255.0f;
                }
                NormalizeSplatPixel(ch[0], ch[1], ch[2], ch[3], dst);
            }
            else if (isSrgb)
            {
                for (int c = 0; c < 3; ++c)
                {
                    const float lin = SrgbByteToLinear(p00[c]) * w00 + SrgbByteToLinear(p10[c]) * w10 +
                        SrgbByteToLinear(p01[c]) * w01 + SrgbByteToLinear(p11[c]) * w11;
                    dst[c] = LinearToSrgbByte(lin);
                }
                const float a = (static_cast<float>(p00[3]) * w00 + static_cast<float>(p10[3]) * w10 +
                    static_cast<float>(p01[3]) * w01 + static_cast<float>(p11[3]) * w11) / 255.0f;
                dst[3] = ClampByte(a);
            }
            else
            {
                for (int c = 0; c < 4; ++c)
                {
                    const float v = (static_cast<float>(p00[c]) * w00 + static_cast<float>(p10[c]) * w10 +
                        static_cast<float>(p01[c]) * w01 + static_cast<float>(p11[c]) * w11) / 255.0f;
                    dst[c] = ClampByte(v);
                }
            }
        }
    }
}

void ResizeR16UnormBilinear(const uint16_t* src, uint32 srcW, uint32 srcH,
    uint32 dstW, uint32 dstH,
    std::vector<uint16_t>& outR16)
{
    if (!src || srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0)
    {
        outR16.clear();
        return;
    }
    if (srcW == dstW && srcH == dstH)
    {
        outR16.assign(src, src + static_cast<size_t>(srcW) * srcH);
        return;
    }
    outR16.resize(static_cast<size_t>(dstW) * dstH);
    const float scaleX = srcW > 1 && dstW > 1 ? static_cast<float>(srcW - 1) / static_cast<float>(dstW - 1) : 0.0f;
    const float scaleY = srcH > 1 && dstH > 1 ? static_cast<float>(srcH - 1) / static_cast<float>(dstH - 1) : 0.0f;

    for (uint32 y = 0; y < dstH; ++y)
    {
        const float sy = static_cast<float>(y) * scaleY;
        const uint32 y0 = (std::min)(static_cast<uint32>(sy), srcH - 1);
        const uint32 y1 = (std::min)(y0 + 1, srcH - 1);
        const float fy = sy - static_cast<float>(y0);

        for (uint32 x = 0; x < dstW; ++x)
        {
            const float sx = static_cast<float>(x) * scaleX;
            const uint32 x0 = (std::min)(static_cast<uint32>(sx), srcW - 1);
            const uint32 x1 = (std::min)(x0 + 1, srcW - 1);
            const float fx = sx - static_cast<float>(x0);

            const float v00 = static_cast<float>(src[static_cast<size_t>(y0) * srcW + x0]);
            const float v10 = static_cast<float>(src[static_cast<size_t>(y0) * srcW + x1]);
            const float v01 = static_cast<float>(src[static_cast<size_t>(y1) * srcW + x0]);
            const float v11 = static_cast<float>(src[static_cast<size_t>(y1) * srcW + x1]);
            const float v = (v00 * (1.0f - fx) + v10 * fx) * (1.0f - fy) +
                (v01 * (1.0f - fx) + v11 * fx) * fy;
            outR16[static_cast<size_t>(y) * dstW + x] =
                static_cast<uint16_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 65535));
        }
    }
}

void BuildRgba8MipChain(std::vector<uint8_t> baseMip0, uint32 width, uint32 height,
    bool isSrgb, bool isNormalMap, bool isSplatWeights,
    std::vector<std::vector<uint8_t>>& outMips)
{
    outMips.clear();
    if (width == 0 || height == 0 || baseMip0.size() != static_cast<size_t>(width) * height * 4u)
        return;

    const uint32 levels = ComputeMipLevelCount(width, height);
    outMips.reserve(levels);
    outMips.push_back(std::move(baseMip0));

    uint32 prevW = width;
    uint32 prevH = height;
    for (uint32 mip = 1; mip < levels; ++mip)
    {
        const uint32 nextW = (std::max)(1u, prevW >> 1);
        const uint32 nextH = (std::max)(1u, prevH >> 1);
        const auto& prev = outMips.back();
        std::vector<uint8_t> next(static_cast<size_t>(nextW) * nextH * 4u);

        for (uint32 y = 0; y < nextH; ++y)
        {
            const uint32 sy0 = (std::min)(y * 2u, prevH - 1);
            const uint32 sy1 = (std::min)(sy0 + 1u, prevH - 1);
            for (uint32 x = 0; x < nextW; ++x)
            {
                const uint32 sx0 = (std::min)(x * 2u, prevW - 1);
                const uint32 sx1 = (std::min)(sx0 + 1u, prevW - 1);
                const uint8_t* p00 = prev.data() + (static_cast<size_t>(sy0) * prevW + sx0) * 4u;
                const uint8_t* p10 = prev.data() + (static_cast<size_t>(sy0) * prevW + sx1) * 4u;
                const uint8_t* p01 = prev.data() + (static_cast<size_t>(sy1) * prevW + sx0) * 4u;
                const uint8_t* p11 = prev.data() + (static_cast<size_t>(sy1) * prevW + sx1) * 4u;
                uint8_t* dst = next.data() + (static_cast<size_t>(y) * nextW + x) * 4u;

                if (isNormalMap)
                {
                    const uint8_t* samples[4] = {p00, p10, p01, p11};
                    float nx = 0.0f, ny = 0.0f, nz = 0.0f;
                    for (const uint8_t* s : samples)
                    {
                        const float x0 = (static_cast<float>(s[0]) / 255.0f) * 2.0f - 1.0f;
                        const float y0 = (static_cast<float>(s[1]) / 255.0f) * 2.0f - 1.0f;
                        const float z0 = std::sqrt((std::max)(0.0f, 1.0f - x0 * x0 - y0 * y0));
                        nx += x0;
                        ny += y0;
                        nz += z0;
                    }
                    RenormalizeNormalRgba(nx * 0.25f, ny * 0.25f, nz * 0.25f, dst);
                }
                else if (isSplatWeights)
                {
                    const float w0 = (p00[0] + p10[0] + p01[0] + p11[0]) * (0.25f / 255.0f);
                    const float w1 = (p00[1] + p10[1] + p01[1] + p11[1]) * (0.25f / 255.0f);
                    const float w2 = (p00[2] + p10[2] + p01[2] + p11[2]) * (0.25f / 255.0f);
                    const float w3 = (p00[3] + p10[3] + p01[3] + p11[3]) * (0.25f / 255.0f);
                    NormalizeSplatPixel(w0, w1, w2, w3, dst);
                }
                else if (isSrgb)
                {
                    for (int c = 0; c < 3; ++c)
                    {
                        const float avgLin = 0.25f * (SrgbByteToLinear(p00[c]) + SrgbByteToLinear(p10[c]) +
                            SrgbByteToLinear(p01[c]) + SrgbByteToLinear(p11[c]));
                        dst[c] = LinearToSrgbByte(avgLin);
                    }
                    dst[3] = static_cast<uint8_t>((static_cast<int>(p00[3]) + p10[3] + p01[3] + p11[3] + 2) >> 2);
                }
                else
                {
                    for (int c = 0; c < 4; ++c)
                        dst[c] = static_cast<uint8_t>((static_cast<int>(p00[c]) + p10[c] + p01[c] + p11[c] + 2) >> 2);
                }
            }
        }
        outMips.push_back(std::move(next));
        prevW = nextW;
        prevH = nextH;
    }
}

// ============================================================================
// TextureMipPayload & TextureSourceSpec
// ============================================================================

bool TextureMipPayload::IsValid() const
{
    if (width == 0 || height == 0 || mipLevels == 0 || format == Surface::FMT_NULL || mips.size() != mipLevels)
        return false;
    for (uint32 mip = 0; mip < mipLevels; ++mip)
    {
        const uint32 mw = (std::max)(1u, width >> mip);
        const uint32 mh = (std::max)(1u, height >> mip);
        const size_t minBytes = Surface::ComputeMipSize(format, mw, mh);
        if (mips[mip].size() < minBytes)
            return false;
    }
    return true;
}

std::uint64_t TextureMipPayload::TotalBytes() const
{
    std::uint64_t total = 0;
    for (const auto& m : mips)
        total += static_cast<std::uint64_t>(m.size());
    return total;
}

const char* TextureSourceKindName(TextureSourceKind kind)
{
    switch (kind)
    {
    case TextureSourceKind::Constant: return "constant";
    case TextureSourceKind::File: return "file";
    case TextureSourceKind::CatalogAsset: return "catalog_asset";
    case TextureSourceKind::Procedural: return "procedural";
    default: return "constant";
    }
}

bool ParseTextureSourceKind(std::string_view text, TextureSourceKind& outKind)
{
    const std::string lower = ToLowerAscii(text);
    if (lower == "constant" || lower == "color") { outKind = TextureSourceKind::Constant; return true; }
    if (lower == "file" || lower == "external") { outKind = TextureSourceKind::File; return true; }
    if (lower == "catalog_asset" || lower == "catalog" || lower == "asset") { outKind = TextureSourceKind::CatalogAsset; return true; }
    if (lower == "procedural" || lower == "generated") { outKind = TextureSourceKind::Procedural; return true; }
    return false;
}

const char* TextureChannelRoleName(TextureChannelRole role)
{
    switch (role)
    {
    case TextureChannelRole::Albedo: return "albedo";
    case TextureChannelRole::Normal: return "normal";
    case TextureChannelRole::Orm: return "orm";
    case TextureChannelRole::Height: return "height";
    case TextureChannelRole::Splat: return "splat";
    case TextureChannelRole::Raw: return "raw";
    default: return "albedo";
    }
}

bool ParseTextureChannelRole(std::string_view text, TextureChannelRole& outRole)
{
    const std::string lower = ToLowerAscii(text);
    if (lower == "albedo" || lower == "base" || lower == "color") { outRole = TextureChannelRole::Albedo; return true; }
    if (lower == "normal") { outRole = TextureChannelRole::Normal; return true; }
    if (lower == "orm") { outRole = TextureChannelRole::Orm; return true; }
    if (lower == "height" || lower == "displacement") { outRole = TextureChannelRole::Height; return true; }
    if (lower == "splat") { outRole = TextureChannelRole::Splat; return true; }
    if (lower == "raw") { outRole = TextureChannelRole::Raw; return true; }
    return false;
}

std::string TextureSourceSpec::BuildCacheKey() const
{
    std::ostringstream oss;
    oss << TextureSourceKindName(kind) << ':';
    switch (kind)
    {
    case TextureSourceKind::Constant:
        oss << std::fixed << std::setprecision(4)
            << constantValue[0] << ',' << constantValue[1] << ',' << constantValue[2] << ',' << constantValue[3];
        break;
    case TextureSourceKind::File:
    {
        std::filesystem::path p = std::filesystem::u8path(path);
        std::error_code ec;
        const auto canon = std::filesystem::weakly_canonical(p, ec);
        std::string norm = (ec ? p.lexically_normal() : canon).generic_u8string();
#if defined(_WIN32)
        norm = ToLowerAscii(norm);
#endif
        std::uint64_t stamp = 0;
        std::uint64_t fsize = 0;
        if (std::filesystem::is_regular_file(p, ec))
        {
            const auto wt = std::filesystem::last_write_time(p, ec);
            if (!ec)
                stamp = static_cast<std::uint64_t>(wt.time_since_epoch().count());
            fsize = std::filesystem::file_size(p, ec);
        }
        oss << norm << "|sz=" << fsize << "|ts=" << stamp
            << "|fy=" << (flipNormalY ? 1 : 0) << "|rw=" << rawWidth << "x" << rawHeight;
        break;
    }
    case TextureSourceKind::CatalogAsset:
        oss << assetId << "|ch=" << TextureChannelRoleName(channel);
        break;
    case TextureSourceKind::Procedural:
        // Anonymous callbacks can also produce CPU-side state which a cached mip payload cannot restore.
        if (proceduralRecipe.empty())
            return {};
        oss << proceduralRecipe << "|h=" << Hex64(Fnv1a64(proceduralParams.dump()));
        break;
    }
    return oss.str();
}

nlohmann::json SerializeTextureSourceSpec(const TextureSourceSpec& spec)
{
    nlohmann::json obj = nlohmann::json::object();
    obj["kind"] = TextureSourceKindName(spec.kind);
    switch (spec.kind)
    {
    case TextureSourceKind::Constant:
        obj["value"] = spec.constantValue;
        break;
    case TextureSourceKind::File:
        obj["path"] = spec.path;
        if (spec.flipNormalY)
            obj["flip_y"] = true;
        if (spec.rawWidth > 0 && spec.rawHeight > 0)
        {
            obj["raw_width"] = spec.rawWidth;
            obj["raw_height"] = spec.rawHeight;
        }
        break;
    case TextureSourceKind::CatalogAsset:
        obj["asset"] = spec.assetId;
        obj["channel"] = TextureChannelRoleName(spec.channel);
        break;
    case TextureSourceKind::Procedural:
        if (!spec.proceduralRecipe.empty())
            obj["recipe"] = spec.proceduralRecipe;
        if (!spec.proceduralParams.is_null() && !spec.proceduralParams.empty())
            obj["params"] = spec.proceduralParams;
        break;
    }
    return obj;
}

bool ParseTextureSourceSpec(const nlohmann::json& value, TextureSourceSpec& outSpec, std::string& error)
{
    error.clear();
    outSpec = TextureSourceSpec{};

    if (value.is_string())
    {
        const std::string s = value.get<std::string>();
        if (s.rfind("asset://", 0) == 0)
        {
            outSpec.kind = TextureSourceKind::CatalogAsset;
            outSpec.assetId = s;
            return true;
        }
        if (s == "procedural")
        {
            outSpec.kind = TextureSourceKind::Procedural;
            return true;
        }
        outSpec.kind = TextureSourceKind::File;
        outSpec.path = s;
        return true;
    }

    if (!value.is_object())
    {
        error = "TextureSourceSpec must be a JSON object or string.";
        return false;
    }

    if (value.contains("kind") && value["kind"].is_string())
    {
        if (!ParseTextureSourceKind(value["kind"].get<std::string>(), outSpec.kind))
        {
            error = "Unknown TextureSourceSpec kind: " + value["kind"].get<std::string>();
            return false;
        }
    }
    else if (value.contains("path"))
    {
        outSpec.kind = TextureSourceKind::File;
    }
    else if (value.contains("asset") || value.contains("asset_id"))
    {
        outSpec.kind = TextureSourceKind::CatalogAsset;
    }
    else if (value.contains("recipe") || value.contains("params"))
    {
        outSpec.kind = TextureSourceKind::Procedural;
    }
    else
    {
        outSpec.kind = TextureSourceKind::Constant;
    }

    if (value.contains("path") && value["path"].is_string())
        outSpec.path = value["path"].get<std::string>();
    if (value.contains("asset") && value["asset"].is_string())
        outSpec.assetId = value["asset"].get<std::string>();
    else if (value.contains("asset_id") && value["asset_id"].is_string())
        outSpec.assetId = value["asset_id"].get<std::string>();
    if (value.contains("channel") && value["channel"].is_string())
    {
        if (!ParseTextureChannelRole(value["channel"].get<std::string>(), outSpec.channel))
        {
            error = "Unknown TextureSourceSpec channel: " + value["channel"].get<std::string>();
            return false;
        }
    }
    if (value.contains("recipe") && value["recipe"].is_string())
        outSpec.proceduralRecipe = value["recipe"].get<std::string>();
    if (value.contains("params"))
        outSpec.proceduralParams = value["params"];
    if (value.contains("flip_y") && value["flip_y"].is_boolean())
        outSpec.flipNormalY = value["flip_y"].get<bool>();
    if (value.contains("raw_width") && value["raw_width"].is_number_unsigned())
        outSpec.rawWidth = value["raw_width"].get<uint32>();
    if (value.contains("raw_height") && value["raw_height"].is_number_unsigned())
        outSpec.rawHeight = value["raw_height"].get<uint32>();
    if (value.contains("value") && value["value"].is_array() && value["value"].size() >= 3)
    {
        outSpec.constantValue[0] = value["value"][0].get<float>();
        outSpec.constantValue[1] = value["value"][1].get<float>();
        outSpec.constantValue[2] = value["value"][2].get<float>();
        outSpec.constantValue[3] = value["value"].size() >= 4 ? value["value"][3].get<float>() : 1.0f;
    }
    return true;
}

// ============================================================================
// ConstantTextureSource
// ============================================================================

ConstantTextureSource::ConstantTextureSource(const std::array<float, 4>& rgba)
    : rgba_(rgba)
{
}

std::string ConstantTextureSource::CacheKey() const
{
    TextureSourceSpec spec;
    spec.kind = TextureSourceKind::Constant;
    spec.constantValue = rgba_;
    return spec.BuildCacheKey();
}

bool ConstantTextureSource::ProducePayload(TextureMipPayload& outPayload,
    const TextureTargetSpec& target,
    std::atomic<bool>& cancelled,
    std::string& error) const
{
    error.clear();
    if (cancelled.load(std::memory_order_relaxed))
    {
        error = "Cancelled.";
        return false;
    }

    const uint32 w = target.width > 0 ? target.width : 4u;
    const uint32 h = target.height > 0 ? target.height : 4u;
    outPayload = TextureMipPayload{};
    outPayload.width = w;
    outPayload.height = h;

    if (target.targetFormat == Surface::FMT_R16_UNORM)
    {
        outPayload.format = Surface::FMT_R16_UNORM;
        outPayload.mipLevels = 1;
        const uint16_t val = ClampUnorm16(rgba_[0]);
        std::vector<uint8_t> bytes(static_cast<size_t>(w) * h * 2u);
        auto* dst = reinterpret_cast<uint16_t*>(bytes.data());
        std::fill(dst, dst + static_cast<size_t>(w) * h, val);
        outPayload.mips.push_back(std::move(bytes));
        return true;
    }

    const bool srgb = TargetFormatIsSrgb(target.targetFormat, target.isSrgb);
    outPayload.format = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;

    uint8_t px[4]{};
    if (target.isSplatWeights)
    {
        NormalizeSplatPixel(rgba_[0], rgba_[1], rgba_[2], rgba_[3], px);
    }
    else if (srgb)
    {
        px[0] = LinearToSrgbByte(rgba_[0]);
        px[1] = LinearToSrgbByte(rgba_[1]);
        px[2] = LinearToSrgbByte(rgba_[2]);
        px[3] = ClampByte(rgba_[3]);
    }
    else
    {
        px[0] = ClampByte(rgba_[0]);
        px[1] = ClampByte(rgba_[1]);
        px[2] = ClampByte(rgba_[2]);
        px[3] = ClampByte(rgba_[3]);
    }

    const uint32 levels = target.generateMips ? ComputeMipLevelCount(w, h) : 1u;
    outPayload.mipLevels = levels;
    outPayload.mips.resize(levels);
    for (uint32 mip = 0; mip < levels; ++mip)
    {
        if (cancelled.load(std::memory_order_relaxed))
        {
            error = "Cancelled.";
            return false;
        }
        const uint32 mw = (std::max)(1u, w >> mip);
        const uint32 mh = (std::max)(1u, h >> mip);
        auto& buf = outPayload.mips[mip];
        buf.resize(static_cast<size_t>(mw) * mh * 4u);
        for (size_t i = 0; i < static_cast<size_t>(mw) * mh; ++i)
            std::memcpy(buf.data() + i * 4u, px, 4u);
    }
    return true;
}

// ============================================================================
// FileTextureSource
// ============================================================================

FileTextureSource::FileTextureSource(std::filesystem::path filePath,
    bool flipNormalY, uint32 rawWidth, uint32 rawHeight)
    : filePath_(std::move(filePath)),
      flipNormalY_(flipNormalY),
      rawWidth_(rawWidth),
      rawHeight_(rawHeight)
{
}

std::string FileTextureSource::CacheKey() const
{
    TextureSourceSpec spec;
    spec.kind = TextureSourceKind::File;
    spec.path = filePath_.u8string();
    spec.flipNormalY = flipNormalY_;
    spec.rawWidth = rawWidth_;
    spec.rawHeight = rawHeight_;
    return spec.BuildCacheKey();
}

bool FileTextureSource::ProducePayload(TextureMipPayload& outPayload,
    const TextureTargetSpec& target,
    std::atomic<bool>& cancelled,
    std::string& error) const
{
    error.clear();
    outPayload = TextureMipPayload{};
    if (cancelled.load(std::memory_order_relaxed))
    {
        error = "Cancelled.";
        return false;
    }

    const std::string ext = ToLowerAscii(filePath_.extension().u8string());

    // 1. Pre-compressed KTX2 fast path (zero recompression when format & mip slice match target).
    if (ext == ".ktx2")
    {
        Ktx2ImageData ktx;
        if (!LoadKtx2File(filePath_, ktx, error))
            return false;
        if (cancelled.load(std::memory_order_relaxed))
        {
            error = "Cancelled.";
            return false;
        }

        const uint32 reqW = target.width > 0 ? target.width : ktx.width;
        const uint32 reqH = target.height > 0 ? target.height : ktx.height;
        const bool sameFormat = (ktx.format == target.targetFormat) ||
            (target.targetFormat == Surface::FMT_NULL);

        if (sameFormat)
        {
            uint32 startMip = ktx.mipLevels;
            for (uint32 mip = 0; mip < ktx.mipLevels; ++mip)
            {
                const uint32 mw = (std::max)(1u, ktx.width >> mip);
                const uint32 mh = (std::max)(1u, ktx.height >> mip);
                if (mw == reqW && mh == reqH)
                {
                    startMip = mip;
                    break;
                }
            }
            if (startMip < ktx.mipLevels)
            {
                const uint32 availableMips = ktx.mipLevels - startMip;
                const uint32 wantedMips = target.generateMips ? availableMips : 1u;
                outPayload.width = reqW;
                outPayload.height = reqH;
                outPayload.format = ktx.format;
                outPayload.mipLevels = wantedMips;
                outPayload.mips.reserve(wantedMips);
                for (uint32 i = 0; i < wantedMips; ++i)
                    outPayload.mips.push_back(std::move(ktx.mips[startMip + i]));
                return outPayload.IsValid();
            }
        }

        // Format or resolution mismatch: unpack BC1/BC4/BC5 on CPU and hand off uncompressed RGBA8 to downstream compressor.
        std::vector<uint8_t> rgba;
        if (!TryUnpackCompressedKtx2Mip0(ktx, rgba, error))
            return false;

        std::vector<uint8_t> resized;
        const bool srgb = TargetFormatIsSrgb(target.targetFormat, target.isSrgb);
        ResizeRgba8Bilinear(rgba.data(), ktx.width, ktx.height, reqW, reqH,
            srgb, target.isNormalMap, target.isSplatWeights, resized);
        outPayload.width = reqW;
        outPayload.height = reqH;
        outPayload.format = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
        if (target.generateMips)
        {
            BuildRgba8MipChain(std::move(resized), reqW, reqH,
                srgb, target.isNormalMap, target.isSplatWeights, outPayload.mips);
            outPayload.mipLevels = static_cast<uint32>(outPayload.mips.size());
        }
        else
        {
            outPayload.mipLevels = 1;
            outPayload.mips.push_back(std::move(resized));
        }
        return outPayload.IsValid();
    }

    // 2. Raw 16-bit unsigned heightmap (.r16 / .raw).
    if (ext == ".r16" || ext == ".raw")
    {
        std::vector<uint8_t> bytes;
        if (!ReadFileBytes(filePath_, bytes, error))
            return false;
        if (bytes.size() < 2 || (bytes.size() % 2u) != 0)
        {
            error = "Raw 16-bit heightmap size must be an even number of bytes: " + filePath_.u8string();
            return false;
        }
        const size_t pixelCount = bytes.size() / 2u;
        uint32 srcW = rawWidth_;
        uint32 srcH = rawHeight_;
        if (srcW == 0 || srcH == 0)
        {
            const uint32 side = static_cast<uint32>(std::lround(std::sqrt(static_cast<double>(pixelCount))));
            if (static_cast<size_t>(side) * side != pixelCount)
            {
                error = "Raw 16-bit heightmap is non-square; specify raw_width and raw_height: " + filePath_.u8string();
                return false;
            }
            srcW = srcH = side;
        }
        else if (static_cast<size_t>(srcW) * srcH != pixelCount)
        {
            error = "Raw 16-bit heightmap byte count does not match raw_width x raw_height.";
            return false;
        }

        const uint32 dstW = target.width > 0 ? target.width : srcW;
        const uint32 dstH = target.height > 0 ? target.height : srcH;
        std::vector<uint16_t> samples;
        ResizeR16UnormBilinear(reinterpret_cast<const uint16_t*>(bytes.data()), srcW, srcH, dstW, dstH, samples);

        if (target.targetFormat == Surface::FMT_R16_UNORM)
        {
            outPayload.width = dstW;
            outPayload.height = dstH;
            outPayload.format = Surface::FMT_R16_UNORM;
            outPayload.mipLevels = 1;
            std::vector<uint8_t> outBytes(samples.size() * 2u);
            std::memcpy(outBytes.data(), samples.data(), outBytes.size());
            outPayload.mips.push_back(std::move(outBytes));
            return outPayload.IsValid();
        }

        std::vector<uint8_t> rgba(static_cast<size_t>(dstW) * dstH * 4u);
        for (size_t i = 0; i < samples.size(); ++i)
        {
            const uint8_t v = static_cast<uint8_t>(samples[i] >> 8);
            rgba[i * 4 + 0] = v;
            rgba[i * 4 + 1] = v;
            rgba[i * 4 + 2] = v;
            rgba[i * 4 + 3] = 255;
        }
        outPayload.width = dstW;
        outPayload.height = dstH;
        outPayload.format = Surface::FMT_R8G8B8A8;
        if (target.generateMips)
        {
            BuildRgba8MipChain(std::move(rgba), dstW, dstH, false, false, false, outPayload.mips);
            outPayload.mipLevels = static_cast<uint32>(outPayload.mips.size());
        }
        else
        {
            outPayload.mipLevels = 1;
            outPayload.mips.push_back(std::move(rgba));
        }
        return outPayload.IsValid();
    }

    // 3. Standard external image files (.png / .jpg / .tga / .bmp).
    std::vector<uint8_t> fileBytes;
    if (!ReadFileBytes(filePath_, fileBytes, error))
        return false;
    if (cancelled.load(std::memory_order_relaxed))
    {
        error = "Cancelled.";
        return false;
    }

    // Preserve full 16-bit precision when loading a 16-bit PNG for R16_UNORM heightmaps.
    if (target.targetFormat == Surface::FMT_R16_UNORM)
    {
        uint32 srcW = 0, srcH = 0;
        std::vector<uint16_t> srcR16;
        bool is16BitPng = false;
        std::string png16Err;
        if (TryDecodePng16Channel0(fileBytes, srcW, srcH, srcR16, is16BitPng, png16Err))
        {
            const uint32 dstW = target.width > 0 ? target.width : srcW;
            const uint32 dstH = target.height > 0 ? target.height : srcH;
            std::vector<uint16_t> dstR16;
            ResizeR16UnormBilinear(srcR16.data(), srcW, srcH, dstW, dstH, dstR16);
            outPayload.width = dstW;
            outPayload.height = dstH;
            outPayload.format = Surface::FMT_R16_UNORM;
            outPayload.mipLevels = 1;
            std::vector<uint8_t> outBytes(dstR16.size() * 2u);
            std::memcpy(outBytes.data(), dstR16.data(), outBytes.size());
            outPayload.mips.push_back(std::move(outBytes));
            return outPayload.IsValid();
        }
        if (is16BitPng && !png16Err.empty())
        {
            error = png16Err;
            return false;
        }
    }

    int imgW = 0, imgH = 0, imgComp = 0;
    const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> decoded(
        stbi_load_from_memory(fileBytes.data(), static_cast<int>(fileBytes.size()), &imgW, &imgH, &imgComp, STBI_rgb_alpha),
        &stbi_image_free);
    if (!decoded || imgW <= 0 || imgH <= 0)
    {
        error = "Failed to decode image file: " + filePath_.u8string();
        return false;
    }

    const uint32 srcW = static_cast<uint32>(imgW);
    const uint32 srcH = static_cast<uint32>(imgH);
    const uint32 dstW = target.width > 0 ? target.width : srcW;
    const uint32 dstH = target.height > 0 ? target.height : srcH;

    if (target.targetFormat == Surface::FMT_R16_UNORM)
    {
        std::vector<uint16_t> srcR16(static_cast<size_t>(srcW) * srcH);
        for (size_t i = 0; i < srcR16.size(); ++i)
            srcR16[i] = static_cast<uint16_t>(static_cast<uint32>(decoded.get()[i * 4u]) * 257u);
        std::vector<uint16_t> dstR16;
        ResizeR16UnormBilinear(srcR16.data(), srcW, srcH, dstW, dstH, dstR16);
        outPayload.width = dstW;
        outPayload.height = dstH;
        outPayload.format = Surface::FMT_R16_UNORM;
        outPayload.mipLevels = 1;
        std::vector<uint8_t> outBytes(dstR16.size() * 2u);
        std::memcpy(outBytes.data(), dstR16.data(), outBytes.size());
        outPayload.mips.push_back(std::move(outBytes));
        return outPayload.IsValid();
    }

    std::vector<uint8_t> rgba(decoded.get(), decoded.get() + static_cast<size_t>(srcW) * srcH * 4u);
    if (target.isNormalMap && (flipNormalY_ || target.flipNormalY))
    {
        for (size_t i = 0; i < static_cast<size_t>(srcW) * srcH; ++i)
            rgba[i * 4u + 1u] = static_cast<uint8_t>(255u - rgba[i * 4u + 1u]);
    }
    if (target.isSplatWeights)
    {
        for (size_t i = 0; i < static_cast<size_t>(srcW) * srcH; ++i)
        {
            uint8_t* p = rgba.data() + i * 4u;
            NormalizeSplatPixel(p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f, p[3] / 255.0f, p);
        }
    }

    const bool srgb = TargetFormatIsSrgb(target.targetFormat, target.isSrgb);
    std::vector<uint8_t> mip0;
    if (srcW != dstW || srcH != dstH)
    {
        ResizeRgba8Bilinear(rgba.data(), srcW, srcH, dstW, dstH,
            srgb, target.isNormalMap, target.isSplatWeights, mip0);
    }
    else
    {
        mip0 = std::move(rgba);
    }

    if (cancelled.load(std::memory_order_relaxed))
    {
        error = "Cancelled.";
        return false;
    }

    outPayload.width = dstW;
    outPayload.height = dstH;
    outPayload.format = srgb ? Surface::FMT_R8G8B8A8_SRGB : Surface::FMT_R8G8B8A8;
    if (target.generateMips)
    {
        BuildRgba8MipChain(std::move(mip0), dstW, dstH,
            srgb, target.isNormalMap, target.isSplatWeights, outPayload.mips);
        outPayload.mipLevels = static_cast<uint32>(outPayload.mips.size());
    }
    else
    {
        outPayload.mipLevels = 1;
        outPayload.mips.push_back(std::move(mip0));
    }
    return outPayload.IsValid();
}

// ============================================================================
// CatalogSurfaceSource
// ============================================================================

CatalogSurfaceSource::CatalogSurfaceSource(std::string assetId,
    TextureChannelRole channel,
    const std::array<float, 4>& fallbackConstant)
    : assetId_(std::move(assetId)),
      channel_(channel),
      fallbackConstant_(fallbackConstant)
{
}

std::string CatalogSurfaceSource::CacheKey() const
{
    TextureSourceSpec spec;
    spec.kind = TextureSourceKind::CatalogAsset;
    spec.assetId = assetId_;
    spec.channel = channel_;
    return spec.BuildCacheKey();
}

bool CatalogSurfaceSource::ProducePayload(TextureMipPayload& outPayload,
    const TextureTargetSpec& target,
    std::atomic<bool>& cancelled,
    std::string& error) const
{
    AssetCatalogEntry entry;
    if (!AssetCatalog::Global().Resolve(assetId_, entry, error))
        return false;
    if (entry.materials.empty())
    {
        ConstantTextureSource fallback(fallbackConstant_);
        return fallback.ProducePayload(outPayload, target, cancelled, error);
    }

    const AssetMaterialSlot& slot = entry.materials.front();
    std::string relPath;
    switch (channel_)
    {
    case TextureChannelRole::Albedo: relPath = slot.albedoTex; break;
    case TextureChannelRole::Normal: relPath = slot.normalTex; break;
    case TextureChannelRole::Orm: relPath = slot.ormTex; break;
    case TextureChannelRole::Height: relPath = slot.heightTex; break;
    default: relPath = slot.albedoTex; break;
    }

    if (relPath.empty())
    {
        ConstantTextureSource fallback(fallbackConstant_);
        return fallback.ProducePayload(outPayload, target, cancelled, error);
    }

    const std::filesystem::path resolved = entry.ResolveAssetFile(relPath);
    FileTextureSource delegate(resolved);
    return delegate.ProducePayload(outPayload, target, cancelled, error);
}

// ============================================================================
// ProceduralTextureSource
// ============================================================================

ProceduralTextureSource::ProceduralTextureSource(TextureSourceSpec spec,
    ProceduralTexturePayloadFn generator,
    bool requiresMainThread)
    : spec_(std::move(spec)),
      generator_(std::move(generator)),
      requiresMainThread_(requiresMainThread),
      cacheKey_(spec_.BuildCacheKey())
{
}

bool ProceduralTextureSource::ProducePayload(TextureMipPayload& outPayload,
    const TextureTargetSpec& target,
    std::atomic<bool>& cancelled,
    std::string& error) const
{
    if (!generator_)
    {
        error = "ProceduralTextureSource has no generator callback bound.";
        return false;
    }
    return generator_(spec_, target, outPayload, cancelled, error);
}

// ============================================================================
// Factory
// ============================================================================

std::shared_ptr<ITextureSource> CreateTextureSourceFromSpec(const TextureSourceSpec& spec,
    ProceduralTexturePayloadFn proceduralGenerator,
    bool proceduralRequiresMainThread)
{
    switch (spec.kind)
    {
    case TextureSourceKind::Constant:
        return std::make_shared<ConstantTextureSource>(spec.constantValue);
    case TextureSourceKind::File:
        return std::make_shared<FileTextureSource>(
            std::filesystem::u8path(spec.path), spec.flipNormalY, spec.rawWidth, spec.rawHeight);
    case TextureSourceKind::CatalogAsset:
        return std::make_shared<CatalogSurfaceSource>(spec.assetId, spec.channel, spec.constantValue);
    case TextureSourceKind::Procedural:
        return std::make_shared<ProceduralTextureSource>(
            spec, std::move(proceduralGenerator), proceduralRequiresMainThread);
    }
    return std::make_shared<ConstantTextureSource>(spec.constantValue);
}

} // namespace Aurora
