#include "TextureCompressor.h"

#include "bc7enc.h"
#include "rgbcx.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>

namespace Aurora::Ingest
{
namespace
{

constexpr std::uint8_t kKtx2Magic[12] = {
    0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A
};

constexpr std::uint32_t kVkFmtR8G8B8A8Unorm = 37;
constexpr std::uint32_t kVkFmtR8G8B8A8Srgb = 43;
constexpr std::uint32_t kVkFmtBc1RgbaUnorm = 133;
constexpr std::uint32_t kVkFmtBc1RgbaSrgb = 134;
constexpr std::uint32_t kVkFmtBc4Unorm = 139;
constexpr std::uint32_t kVkFmtBc5Unorm = 141;
constexpr std::uint32_t kVkFmtBc7Unorm = 145;
constexpr std::uint32_t kVkFmtBc7Srgb = 146;

void EnsureEncodersInitialized()
{
    static std::once_flag once;
    std::call_once(once, [] {
        rgbcx::init(rgbcx::bc1_approx_mode::cBC1Ideal);
        bc7enc_compress_block_init();
    });
}

float SrgbByteToLinear(std::uint8_t b)
{
    const float c = static_cast<float>(b) / 255.0f;
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

std::uint8_t LinearToSrgbByte(float v)
{
    v = std::clamp(v, 0.0f, 1.0f);
    const float s = v <= 0.0031308f ? (12.92f * v) : (1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f);
    return static_cast<std::uint8_t>(std::lround(std::clamp(s, 0.0f, 1.0f) * 255.0f));
}

std::uint8_t UnitFloatToByte(float v)
{
    return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

std::uint32_t SurfaceFormatToVk(Surface::Format fmt)
{
    switch (fmt)
    {
    case Surface::FMT_R8G8B8A8: return kVkFmtR8G8B8A8Unorm;
    case Surface::FMT_R8G8B8A8_SRGB: return kVkFmtR8G8B8A8Srgb;
    case Surface::FMT_BC1_UNORM: return kVkFmtBc1RgbaUnorm;
    case Surface::FMT_BC1_SRGB: return kVkFmtBc1RgbaSrgb;
    case Surface::FMT_BC4_UNORM: return kVkFmtBc4Unorm;
    case Surface::FMT_BC5_UNORM: return kVkFmtBc5Unorm;
    case Surface::FMT_BC7_UNORM: return kVkFmtBc7Unorm;
    case Surface::FMT_BC7_SRGB: return kVkFmtBc7Srgb;
    default: return 0u;
    }
}

void WriteU32(std::uint8_t* dst, std::uint32_t v)
{
    std::memcpy(dst, &v, sizeof(v));
}

void WriteU64(std::uint8_t* dst, std::uint64_t v)
{
    std::memcpy(dst, &v, sizeof(v));
}

std::uint8_t SampleChannelBilinear(const SourceImage& img, float u, float v, int ch)
{
    const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>((std::max)(1, img.width - 1));
    const float fy = std::clamp(v, 0.0f, 1.0f) * static_cast<float>((std::max)(1, img.height - 1));
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const int x1 = (std::min)(x0 + 1, img.width - 1);
    const int y1 = (std::min)(y0 + 1, img.height - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    auto at = [&](int x, int y) -> float {
        return static_cast<float>(img.rgba[(static_cast<std::size_t>(y) * img.width + x) * 4u + static_cast<std::size_t>(ch)]);
    };
    const float top = at(x0, y0) * (1.0f - tx) + at(x1, y0) * tx;
    const float bot = at(x0, y1) * (1.0f - tx) + at(x1, y1) * tx;
    return static_cast<std::uint8_t>(std::lround(std::clamp(top * (1.0f - ty) + bot * ty, 0.0f, 255.0f)));
}

void ExtractBlock4x4(const SourceImage& img, int bx, int by, std::uint8_t outBlock[64])
{
    for (int py = 0; py < 4; ++py)
    {
        const int sy = (std::min)(by * 4 + py, img.height - 1);
        for (int px = 0; px < 4; ++px)
        {
            const int sx = (std::min)(bx * 4 + px, img.width - 1);
            const std::uint8_t* src = &img.rgba[(static_cast<std::size_t>(sy) * img.width + sx) * 4u];
            std::memcpy(&outBlock[(py * 4 + px) * 4], src, 4);
        }
    }
}

SourceImage DownsampleHalf(const SourceImage& src, const MipGenOptions& opts)
{
    SourceImage dst;
    dst.width = (std::max)(1, src.width / 2);
    dst.height = (std::max)(1, src.height / 2);
    dst.rgba.resize(static_cast<std::size_t>(dst.width) * static_cast<std::size_t>(dst.height) * 4u, 255u);

    const float scaleX = static_cast<float>(src.width) / static_cast<float>(dst.width);
    const float scaleY = static_cast<float>(src.height) / static_cast<float>(dst.height);

    for (int y = 0; y < dst.height; ++y)
    {
        const int sy0 = static_cast<int>(std::floor(static_cast<float>(y) * scaleY));
        const int sy1 = (std::min)(src.height, (std::max)(sy0 + 1, static_cast<int>(std::ceil(static_cast<float>(y + 1) * scaleY))));
        for (int x = 0; x < dst.width; ++x)
        {
            const int sx0 = static_cast<int>(std::floor(static_cast<float>(x) * scaleX));
            const int sx1 = (std::min)(src.width, (std::max)(sx0 + 1, static_cast<int>(std::ceil(static_cast<float>(x + 1) * scaleX))));

            float acc[4]{0.0f, 0.0f, 0.0f, 0.0f};
            int count = 0;
            for (int sy = sy0; sy < sy1; ++sy)
            {
                for (int sx = sx0; sx < sx1; ++sx)
                {
                    const std::uint8_t* p = &src.rgba[(static_cast<std::size_t>(sy) * src.width + sx) * 4u];
                    if (opts.isNormal)
                    {
                        float nx = (static_cast<float>(p[0]) / 255.0f) * 2.0f - 1.0f;
                        float ny = (static_cast<float>(p[1]) / 255.0f) * 2.0f - 1.0f;
                        float nz = (static_cast<float>(p[2]) / 255.0f) * 2.0f - 1.0f;
                        if (nz <= 0.0f)
                            nz = std::sqrt((std::max)(0.0f, 1.0f - nx * nx - ny * ny));
                        acc[0] += nx;
                        acc[1] += ny;
                        acc[2] += nz;
                        acc[3] += 1.0f;
                    }
                    else if (opts.isSrgb)
                    {
                        acc[0] += SrgbByteToLinear(p[0]);
                        acc[1] += SrgbByteToLinear(p[1]);
                        acc[2] += SrgbByteToLinear(p[2]);
                        acc[3] += static_cast<float>(p[3]) / 255.0f;
                    }
                    else
                    {
                        acc[0] += static_cast<float>(p[0]) / 255.0f;
                        acc[1] += static_cast<float>(p[1]) / 255.0f;
                        acc[2] += static_cast<float>(p[2]) / 255.0f;
                        acc[3] += static_cast<float>(p[3]) / 255.0f;
                    }
                    ++count;
                }
            }
            const float inv = count > 0 ? (1.0f / static_cast<float>(count)) : 1.0f;
            std::uint8_t* out = &dst.rgba[(static_cast<std::size_t>(y) * dst.width + x) * 4u];
            if (opts.isNormal)
            {
                float nx = acc[0] * inv;
                float ny = acc[1] * inv;
                float nz = acc[2] * inv;
                const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (len > 1e-5f) { nx /= len; ny /= len; nz /= len; }
                else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
                out[0] = UnitFloatToByte(nx * 0.5f + 0.5f);
                out[1] = UnitFloatToByte(ny * 0.5f + 0.5f);
                out[2] = UnitFloatToByte(nz * 0.5f + 0.5f);
                out[3] = 255u;
            }
            else if (opts.isSrgb)
            {
                out[0] = LinearToSrgbByte(acc[0] * inv);
                out[1] = LinearToSrgbByte(acc[1] * inv);
                out[2] = LinearToSrgbByte(acc[2] * inv);
                out[3] = UnitFloatToByte(acc[3] * inv);
            }
            else
            {
                out[0] = UnitFloatToByte(acc[0] * inv);
                out[1] = UnitFloatToByte(acc[1] * inv);
                out[2] = UnitFloatToByte(acc[2] * inv);
                out[3] = UnitFloatToByte(acc[3] * inv);
            }
        }
    }
    return dst;
}

void ApplyAlphaCoverageScaling(SourceImage& img, float targetCoverage, float cutoff)
{
    if (!img.IsValid() || targetCoverage <= 0.001f || targetCoverage >= 0.999f)
        return;
    const std::size_t pixels = static_cast<std::size_t>(img.width) * static_cast<std::size_t>(img.height);
    auto evalCoverage = [&](float scale) -> float {
        std::size_t passed = 0;
        for (std::size_t i = 0; i < pixels; ++i)
        {
            const float a = (static_cast<float>(img.rgba[i * 4u + 3u]) / 255.0f) * scale;
            if (a >= cutoff)
                ++passed;
        }
        return static_cast<float>(passed) / static_cast<float>(pixels);
    };

    float lo = 0.1f;
    float hi = 8.0f;
    for (int iter = 0; iter < 14; ++iter)
    {
        const float mid = 0.5f * (lo + hi);
        if (evalCoverage(mid) < targetCoverage)
            lo = mid;
        else
            hi = mid;
    }
    const float bestScale = 0.5f * (lo + hi);
    for (std::size_t i = 0; i < pixels; ++i)
    {
        const float scaled = (static_cast<float>(img.rgba[i * 4u + 3u]) / 255.0f) * bestScale;
        img.rgba[i * 4u + 3u] = UnitFloatToByte(scaled);
    }
}

} // namespace

SourceImage ResizeImage(const SourceImage& src, int dstWidth, int dstHeight, bool isSrgb, bool isNormal)
{
    if (!src.IsValid() || dstWidth <= 0 || dstHeight <= 0)
        return {};
    if (src.width == dstWidth && src.height == dstHeight)
        return src;

    SourceImage dst;
    dst.width = dstWidth;
    dst.height = dstHeight;
    dst.rgba.resize(static_cast<std::size_t>(dstWidth) * static_cast<std::size_t>(dstHeight) * 4u, 255u);

    const float scaleX = static_cast<float>(src.width) / static_cast<float>(dstWidth);
    const float scaleY = static_cast<float>(src.height) / static_cast<float>(dstHeight);
    const bool downscale = (dstWidth < src.width) || (dstHeight < src.height);

    for (int y = 0; y < dstHeight; ++y)
    {
        for (int x = 0; x < dstWidth; ++x)
        {
            std::uint8_t* out = &dst.rgba[(static_cast<std::size_t>(y) * dstWidth + x) * 4u];
            if (downscale)
            {
                const int sx0 = static_cast<int>(std::floor(static_cast<float>(x) * scaleX));
                const int sx1 = (std::min)(src.width, (std::max)(sx0 + 1, static_cast<int>(std::ceil(static_cast<float>(x + 1) * scaleX))));
                const int sy0 = static_cast<int>(std::floor(static_cast<float>(y) * scaleY));
                const int sy1 = (std::min)(src.height, (std::max)(sy0 + 1, static_cast<int>(std::ceil(static_cast<float>(y + 1) * scaleY))));

                float acc[4]{0.0f, 0.0f, 0.0f, 0.0f};
                int count = 0;
                for (int sy = sy0; sy < sy1; ++sy)
                {
                    for (int sx = sx0; sx < sx1; ++sx)
                    {
                        const std::uint8_t* p = &src.rgba[(static_cast<std::size_t>(sy) * src.width + sx) * 4u];
                        if (isNormal)
                        {
                            float nx = (static_cast<float>(p[0]) / 255.0f) * 2.0f - 1.0f;
                            float ny = (static_cast<float>(p[1]) / 255.0f) * 2.0f - 1.0f;
                            float nz = (static_cast<float>(p[2]) / 255.0f) * 2.0f - 1.0f;
                            if (nz <= 0.0f)
                                nz = std::sqrt((std::max)(0.0f, 1.0f - nx * nx - ny * ny));
                            acc[0] += nx; acc[1] += ny; acc[2] += nz; acc[3] += 1.0f;
                        }
                        else if (isSrgb)
                        {
                            acc[0] += SrgbByteToLinear(p[0]);
                            acc[1] += SrgbByteToLinear(p[1]);
                            acc[2] += SrgbByteToLinear(p[2]);
                            acc[3] += static_cast<float>(p[3]) / 255.0f;
                        }
                        else
                        {
                            for (int c = 0; c < 4; ++c)
                                acc[c] += static_cast<float>(p[c]) / 255.0f;
                        }
                        ++count;
                    }
                }
                const float inv = count > 0 ? (1.0f / static_cast<float>(count)) : 1.0f;
                if (isNormal)
                {
                    float nx = acc[0] * inv, ny = acc[1] * inv, nz = acc[2] * inv;
                    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                    if (len > 1e-5f) { nx /= len; ny /= len; nz /= len; }
                    else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
                    out[0] = UnitFloatToByte(nx * 0.5f + 0.5f);
                    out[1] = UnitFloatToByte(ny * 0.5f + 0.5f);
                    out[2] = UnitFloatToByte(nz * 0.5f + 0.5f);
                    out[3] = 255u;
                }
                else if (isSrgb)
                {
                    out[0] = LinearToSrgbByte(acc[0] * inv);
                    out[1] = LinearToSrgbByte(acc[1] * inv);
                    out[2] = LinearToSrgbByte(acc[2] * inv);
                    out[3] = UnitFloatToByte(acc[3] * inv);
                }
                else
                {
                    for (int c = 0; c < 4; ++c)
                        out[c] = UnitFloatToByte(acc[c] * inv);
                }
            }
            else
            {
                const float u = dstWidth > 1 ? static_cast<float>(x) / static_cast<float>(dstWidth - 1) : 0.0f;
                const float v = dstHeight > 1 ? static_cast<float>(y) / static_cast<float>(dstHeight - 1) : 0.0f;
                for (int c = 0; c < 4; ++c)
                    out[c] = SampleChannelBilinear(src, u, v, c);
            }
        }
    }
    return dst;
}

SourceImage FitAndAlignImage(const SourceImage& src, std::uint32_t maxDim, bool isSrgb, bool isNormal)
{
    if (!src.IsValid())
        return {};
    int targetW = src.width;
    int targetH = src.height;
    const int limit = static_cast<int>((std::max)(std::uint32_t{4}, maxDim));
    if (targetW > limit || targetH > limit)
    {
        const float ratio = static_cast<float>(limit) / static_cast<float>((std::max)(targetW, targetH));
        targetW = (std::max)(1, static_cast<int>(std::lround(static_cast<float>(targetW) * ratio)));
        targetH = (std::max)(1, static_cast<int>(std::lround(static_cast<float>(targetH) * ratio)));
    }
    if (targetW >= 4 && (targetW % 4) != 0)
        targetW = (std::max)(4, (targetW + 2) / 4 * 4);
    if (targetH >= 4 && (targetH % 4) != 0)
        targetH = (std::max)(4, (targetH + 2) / 4 * 4);
    targetW = (std::min)(targetW, limit);
    targetH = (std::min)(targetH, limit);
    return ResizeImage(src, targetW, targetH, isSrgb, isNormal);
}

float ComputeAlphaCoverage(const SourceImage& img, float alphaCutoff)
{
    if (!img.IsValid())
        return 1.0f;
    const std::size_t pixels = static_cast<std::size_t>(img.width) * static_cast<std::size_t>(img.height);
    std::size_t passed = 0;
    for (std::size_t i = 0; i < pixels; ++i)
    {
        if (static_cast<float>(img.rgba[i * 4u + 3u]) / 255.0f >= alphaCutoff)
            ++passed;
    }
    return static_cast<float>(passed) / static_cast<float>(pixels);
}

std::vector<SourceImage> GenerateMipChain(const SourceImage& base, const MipGenOptions& opts)
{
    std::vector<SourceImage> mips;
    if (!base.IsValid())
        return mips;

    mips.push_back(base);
    const float targetCoverage = opts.preserveAlphaCoverage
        ? ComputeAlphaCoverage(base, opts.alphaCutoff)
        : 1.0f;

    // Keep an unscaled running mip so alpha-coverage scaling on mip K does not distort mip K+1.
    SourceImage unscaledPrev = base;
    while (unscaledPrev.width > 1 || unscaledPrev.height > 1)
    {
        SourceImage nextUnscaled = DownsampleHalf(unscaledPrev, opts);
        SourceImage nextOut = nextUnscaled;
        if (opts.preserveAlphaCoverage)
            ApplyAlphaCoverageScaling(nextOut, targetCoverage, opts.alphaCutoff);
        mips.push_back(std::move(nextOut));
        unscaledPrev = std::move(nextUnscaled);
    }
    return mips;
}

SourceImage BuildAlbedoWithOpacity(const SourceMaterial& mat, std::uint32_t maxDim, bool& outHasNonOpaqueAlpha)
{
    outHasNonOpaqueAlpha = false;
    if (!mat.albedo.IsValid() && !mat.opacity.IsValid())
        return {};

    SourceImage albedo = mat.albedo.IsValid()
        ? FitAndAlignImage(mat.albedo, maxDim, true, false)
        : SourceImage{};
    SourceImage opacity = mat.opacity.IsValid()
        ? FitAndAlignImage(mat.opacity, maxDim, false, false)
        : SourceImage{};

    int outW = albedo.IsValid() ? albedo.width : opacity.width;
    int outH = albedo.IsValid() ? albedo.height : opacity.height;
    if (albedo.IsValid() && opacity.IsValid())
    {
        outW = (std::max)(albedo.width, opacity.width);
        outH = (std::max)(albedo.height, opacity.height);
        if (albedo.width != outW || albedo.height != outH)
            albedo = ResizeImage(albedo, outW, outH, true, false);
        if (opacity.width != outW || opacity.height != outH)
            opacity = ResizeImage(opacity, outW, outH, false, false);
    }

    SourceImage out;
    out.width = outW;
    out.height = outH;
    out.rgba.resize(static_cast<std::size_t>(outW) * static_cast<std::size_t>(outH) * 4u, 255u);
    const std::size_t pixels = static_cast<std::size_t>(outW) * static_cast<std::size_t>(outH);
    for (std::size_t i = 0; i < pixels; ++i)
    {
        if (albedo.IsValid())
        {
            out.rgba[i * 4u + 0u] = albedo.rgba[i * 4u + 0u];
            out.rgba[i * 4u + 1u] = albedo.rgba[i * 4u + 1u];
            out.rgba[i * 4u + 2u] = albedo.rgba[i * 4u + 2u];
            out.rgba[i * 4u + 3u] = albedo.rgba[i * 4u + 3u];
        }
        if (opacity.IsValid())
            out.rgba[i * 4u + 3u] = opacity.rgba[i * 4u + 0u];
        if (out.rgba[i * 4u + 3u] < 250u)
            outHasNonOpaqueAlpha = true;
    }
    return out;
}

SourceImage BuildPackedOrmImage(const SourceMaterial& mat, std::uint32_t maxDim)
{
    const bool hasAny = mat.orm.IsValid() || mat.ao.IsValid() || mat.roughness.IsValid() || mat.metallic.IsValid();
    if (!hasAny)
        return {};

    SourceImage orm = mat.orm.IsValid() ? FitAndAlignImage(mat.orm, maxDim, false, false) : SourceImage{};
    SourceImage ao = mat.ao.IsValid() ? FitAndAlignImage(mat.ao, maxDim, false, false) : SourceImage{};
    SourceImage rough = mat.roughness.IsValid() ? FitAndAlignImage(mat.roughness, maxDim, false, false) : SourceImage{};
    SourceImage metal = mat.metallic.IsValid() ? FitAndAlignImage(mat.metallic, maxDim, false, false) : SourceImage{};

    int outW = 1, outH = 1;
    for (const auto* img : {&orm, &ao, &rough, &metal})
    {
        if (img->IsValid())
        {
            outW = (std::max)(outW, img->width);
            outH = (std::max)(outH, img->height);
        }
    }
    if (orm.IsValid() && (orm.width != outW || orm.height != outH))
        orm = ResizeImage(orm, outW, outH, false, false);
    if (ao.IsValid() && (ao.width != outW || ao.height != outH))
        ao = ResizeImage(ao, outW, outH, false, false);
    if (rough.IsValid() && (rough.width != outW || rough.height != outH))
        rough = ResizeImage(rough, outW, outH, false, false);
    if (metal.IsValid() && (metal.width != outW || metal.height != outH))
        metal = ResizeImage(metal, outW, outH, false, false);

    SourceImage out;
    out.width = outW;
    out.height = outH;
    out.rgba.resize(static_cast<std::size_t>(outW) * static_cast<std::size_t>(outH) * 4u, 255u);
    const std::size_t pixels = static_cast<std::size_t>(outW) * static_cast<std::size_t>(outH);

    // If a channel has no texture, fill neutral 255 so material scalar factors remain effective.
    // Exception: if metallic has no texture and ORM is absent, keep B=255 and rely on metallicFactor (default 0 for non-metals).
    for (std::size_t i = 0; i < pixels; ++i)
    {
        const std::size_t off = i * 4u;
        const std::uint8_t rVal = ao.IsValid() ? ao.rgba[off + 0u] : (orm.IsValid() ? orm.rgba[off + 0u] : 255u);
        std::uint8_t gVal = rough.IsValid() ? rough.rgba[off + 0u] : (orm.IsValid() ? orm.rgba[off + 1u] : 255u);
        if (rough.IsValid() && mat.roughnessIsGloss)
            gVal = static_cast<std::uint8_t>(255u - gVal);
        const std::uint8_t bVal = metal.IsValid() ? metal.rgba[off + 0u] : (orm.IsValid() ? orm.rgba[off + 2u] : 255u);

        out.rgba[off + 0u] = rVal;
        out.rgba[off + 1u] = gVal;
        out.rgba[off + 2u] = bVal;
        out.rgba[off + 3u] = 255u;
    }
    return out;
}

SourceImage BuildStandardNormalImage(const SourceMaterial& mat, NormalConvention convention, std::uint32_t maxDim)
{
    if (!mat.normal.IsValid())
        return {};
    SourceImage img = FitAndAlignImage(mat.normal, maxDim, false, true);
    const bool flipY = (convention == NormalConvention::DirectX) ||
        (convention == NormalConvention::Auto && mat.normalIsDirectX);

    const std::size_t pixels = static_cast<std::size_t>(img.width) * static_cast<std::size_t>(img.height);
    for (std::size_t i = 0; i < pixels; ++i)
    {
        std::uint8_t* p = &img.rgba[i * 4u];
        float nx = (static_cast<float>(p[0]) / 255.0f) * 2.0f - 1.0f;
        float ny = (static_cast<float>(p[1]) / 255.0f) * 2.0f - 1.0f;
        if (flipY)
            ny = -ny;
        float nz = (static_cast<float>(p[2]) / 255.0f) * 2.0f - 1.0f;
        if (nz <= 0.0f)
            nz = std::sqrt((std::max)(0.0f, 1.0f - nx * nx - ny * ny));
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len > 1e-5f) { nx /= len; ny /= len; nz /= len; }
        else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
        p[0] = UnitFloatToByte(nx * 0.5f + 0.5f);
        p[1] = UnitFloatToByte(ny * 0.5f + 0.5f);
        p[2] = UnitFloatToByte(nz * 0.5f + 0.5f);
        p[3] = 255u;
    }
    return img;
}

void ComputeMaterialColorMetrics(const SourceMaterial& mat, const SourceImage* preparedAlbedo,
    const SourceImage* preparedOrm, std::array<float, 3>& outAvgAlbedoLinear, float& outAvgRoughness)
{
    const bool masked = (mat.alphaMode == "mask");
    if (preparedAlbedo && preparedAlbedo->IsValid())
    {
        const std::size_t pixels = static_cast<std::size_t>(preparedAlbedo->width) *
            static_cast<std::size_t>(preparedAlbedo->height);
        double sumR = 0.0, sumG = 0.0, sumB = 0.0;
        std::size_t count = 0;
        for (std::size_t i = 0; i < pixels; ++i)
        {
            const std::uint8_t* p = &preparedAlbedo->rgba[i * 4u];
            if (masked && (static_cast<float>(p[3]) / 255.0f) < mat.alphaCutoff)
                continue;
            sumR += static_cast<double>(SrgbByteToLinear(p[0]) * mat.baseColorFactor[0]);
            sumG += static_cast<double>(SrgbByteToLinear(p[1]) * mat.baseColorFactor[1]);
            sumB += static_cast<double>(SrgbByteToLinear(p[2]) * mat.baseColorFactor[2]);
            ++count;
        }
        if (count > 0)
        {
            outAvgAlbedoLinear = {
                static_cast<float>(sumR / static_cast<double>(count)),
                static_cast<float>(sumG / static_cast<double>(count)),
                static_cast<float>(sumB / static_cast<double>(count)),
            };
        }
        else
        {
            outAvgAlbedoLinear = {mat.baseColorFactor[0], mat.baseColorFactor[1], mat.baseColorFactor[2]};
        }
    }
    else
    {
        outAvgAlbedoLinear = {mat.baseColorFactor[0], mat.baseColorFactor[1], mat.baseColorFactor[2]};
    }

    if (preparedOrm && preparedOrm->IsValid())
    {
        const std::size_t pixels = static_cast<std::size_t>(preparedOrm->width) *
            static_cast<std::size_t>(preparedOrm->height);
        double sumRough = 0.0;
        for (std::size_t i = 0; i < pixels; ++i)
            sumRough += static_cast<double>(preparedOrm->rgba[i * 4u + 1u]) / 255.0;
        outAvgRoughness = std::clamp(
            static_cast<float>(sumRough / static_cast<double>(pixels)) * mat.roughnessFactor, 0.04f, 1.0f);
    }
    else
    {
        outAvgRoughness = std::clamp(mat.roughnessFactor, 0.04f, 1.0f);
    }
}

bool EncodeKtx2FromMipChain(const std::vector<SourceImage>& mips, Surface::Format format,
    std::uint32_t workerThreads, std::vector<std::uint8_t>& outBytes, CompressedTextureStats& outStats,
    std::string& error)
{
    error.clear();
    outBytes.clear();
    outStats = {};

    if (mips.empty() || !mips.front().IsValid())
    {
        error = "Cannot encode empty mip chain to KTX2.";
        return false;
    }
    const std::uint32_t vkFormat = SurfaceFormatToVk(format);
    if (vkFormat == 0u)
    {
        error = "Unsupported target KTX2 surface format.";
        return false;
    }

    EnsureEncodersInitialized();

    const std::uint32_t hwThreads = (std::max)(1u, std::thread::hardware_concurrency());
    const std::uint32_t numThreads = workerThreads > 0u
        ? (std::min)(workerThreads, 16u)
        : (std::min)(hwThreads, 8u);

    bc7enc_compress_block_params bc7Params{};
    bc7enc_compress_block_params_init(&bc7Params);
    bc7Params.m_max_partitions = 16;
    bc7Params.m_uber_level = 0;
    if (format == Surface::FMT_BC7_SRGB)
        bc7enc_compress_block_params_init_perceptual_weights(&bc7Params);
    else
        bc7enc_compress_block_params_init_linear_weights(&bc7Params);

    std::vector<std::vector<std::uint8_t>> encodedLevels(mips.size());
    std::uint64_t rawTotal = 0;
    std::uint64_t compTotal = 0;

    for (std::size_t level = 0; level < mips.size(); ++level)
    {
        const SourceImage& img = mips[level];
        if (!img.IsValid())
        {
            error = "Invalid mip image at level " + std::to_string(level);
            return false;
        }
        rawTotal += static_cast<std::uint64_t>(img.width) * static_cast<std::size_t>(img.height) * 4u;

        if (!Surface::IsCompressed(format))
        {
            encodedLevels[level] = img.rgba;
            compTotal += encodedLevels[level].size();
            continue;
        }

        const int blocksX = (img.width + 3) / 4;
        const int blocksY = (img.height + 3) / 4;
        const std::size_t blockBytes = Surface::GetBlockBytes(format);
        std::vector<std::uint8_t> levelBuf(static_cast<std::size_t>(blocksX) * static_cast<std::size_t>(blocksY) * blockBytes);

        auto encodeRowRange = [&](int yBegin, int yEnd) {
            std::uint8_t blockPixels[64]{};
            for (int by = yBegin; by < yEnd; ++by)
            {
                for (int bx = 0; bx < blocksX; ++bx)
                {
                    ExtractBlock4x4(img, bx, by, blockPixels);
                    std::uint8_t* dst = levelBuf.data() +
                        (static_cast<std::size_t>(by) * static_cast<std::size_t>(blocksX) + static_cast<std::size_t>(bx)) * blockBytes;
                    switch (format)
                    {
                    case Surface::FMT_BC1_UNORM:
                    case Surface::FMT_BC1_SRGB:
                        rgbcx::encode_bc1(10u, dst, blockPixels, true, false);
                        break;
                    case Surface::FMT_BC4_UNORM:
                        rgbcx::encode_bc4(dst, blockPixels, 4u);
                        break;
                    case Surface::FMT_BC5_UNORM:
                        rgbcx::encode_bc5(dst, blockPixels, 0u, 1u, 4u);
                        break;
                    case Surface::FMT_BC7_UNORM:
                    case Surface::FMT_BC7_SRGB:
                        bc7enc_compress_block(dst, blockPixels, &bc7Params);
                        break;
                    default:
                        break;
                    }
                }
            }
        };

        const int totalBlocks = blocksX * blocksY;
        if (numThreads > 1u && blocksY >= 4 && totalBlocks >= 64)
        {
            const std::uint32_t activeThreads = (std::min)(numThreads, static_cast<std::uint32_t>(blocksY));
            std::vector<std::thread> workers;
            workers.reserve(activeThreads);
            for (std::uint32_t t = 0; t < activeThreads; ++t)
            {
                const int y0 = (blocksY * static_cast<int>(t)) / static_cast<int>(activeThreads);
                const int y1 = (blocksY * static_cast<int>(t + 1)) / static_cast<int>(activeThreads);
                workers.emplace_back(encodeRowRange, y0, y1);
            }
            for (auto& w : workers)
                w.join();
        }
        else
        {
            encodeRowRange(0, blocksY);
        }

        compTotal += levelBuf.size();
        encodedLevels[level] = std::move(levelBuf);
    }

    const std::uint32_t levelCount = static_cast<std::uint32_t>(mips.size());
    const std::size_t headerSize = 80u;
    const std::size_t tableSize = static_cast<std::size_t>(levelCount) * 24u;
    std::size_t payloadStart = headerSize + tableSize;
    payloadStart = (payloadStart + 15u) & ~std::size_t{15u};

    std::size_t totalSize = payloadStart;
    std::vector<std::uint64_t> offsets(levelCount, 0u);
    for (std::uint32_t l = 0; l < levelCount; ++l)
    {
        totalSize = (totalSize + 15u) & ~std::size_t{15u};
        offsets[l] = totalSize;
        totalSize += encodedLevels[l].size();
    }

    outBytes.assign(totalSize, 0u);
    std::memcpy(outBytes.data(), kKtx2Magic, sizeof(kKtx2Magic));
    WriteU32(outBytes.data() + 12, vkFormat);
    WriteU32(outBytes.data() + 16, 1u); // typeSize
    WriteU32(outBytes.data() + 20, static_cast<std::uint32_t>(mips.front().width));
    WriteU32(outBytes.data() + 24, static_cast<std::uint32_t>(mips.front().height));
    WriteU32(outBytes.data() + 28, 0u); // pixelDepth
    WriteU32(outBytes.data() + 32, 0u); // layerCount
    WriteU32(outBytes.data() + 36, 1u); // faceCount
    WriteU32(outBytes.data() + 40, levelCount);
    WriteU32(outBytes.data() + 44, 0u); // supercompressionScheme = none

    for (std::uint32_t l = 0; l < levelCount; ++l)
    {
        std::uint8_t* entry = outBytes.data() + headerSize + static_cast<std::size_t>(l) * 24u;
        const std::uint64_t len = encodedLevels[l].size();
        WriteU64(entry + 0, offsets[l]);
        WriteU64(entry + 8, len);
        WriteU64(entry + 16, len);
        if (len > 0)
            std::memcpy(outBytes.data() + offsets[l], encodedLevels[l].data(), static_cast<std::size_t>(len));
    }

    outStats.width = static_cast<std::uint32_t>(mips.front().width);
    outStats.height = static_cast<std::uint32_t>(mips.front().height);
    outStats.mipLevels = levelCount;
    outStats.format = format;
    outStats.rawRgba8MipBytes = rawTotal;
    outStats.compressedMipBytes = compTotal;
    return true;
}

bool CompressAndWriteKtx2(const SourceImage& image, TextureKind kind, bool hasAlphaMask, float alphaCutoff,
    CompressionProfile profile, TextureEncoderBackend backend, const std::filesystem::path& externalEncoderPath,
    std::uint32_t workerThreads, const std::filesystem::path& outPath, CompressedTextureStats& outStats,
    std::string& error)
{
    if (backend == TextureEncoderBackend::External)
    {
        if (externalEncoderPath.empty() || !std::filesystem::exists(externalEncoderPath))
        {
            error = "External texture encoder path is missing or does not exist. Use --encoder builtin or pass --external-encoder <path>.";
            return false;
        }
        // Reserved hook for external toktx/texconv integration; builtin encoder is default.
        error = "External encoder invocation is not configured for this build; use --encoder builtin.";
        return false;
    }

    if (!image.IsValid())
    {
        error = "Input image is empty or invalid.";
        return false;
    }

    MipGenOptions mipOpts;
    Surface::Format targetFormat = Surface::FMT_BC7_UNORM;
    switch (kind)
    {
    case TextureKind::AlbedoSrgb:
        mipOpts.isSrgb = true;
        mipOpts.preserveAlphaCoverage = hasAlphaMask;
        mipOpts.alphaCutoff = alphaCutoff;
        targetFormat = (profile == CompressionProfile::Bc1 && !hasAlphaMask)
            ? Surface::FMT_BC1_SRGB
            : Surface::FMT_BC7_SRGB;
        break;
    case TextureKind::NormalUnorm:
        mipOpts.isNormal = true;
        targetFormat = Surface::FMT_BC5_UNORM;
        break;
    case TextureKind::OrmUnorm:
        targetFormat = (profile == CompressionProfile::Bc1)
            ? Surface::FMT_BC1_UNORM
            : Surface::FMT_BC7_UNORM;
        break;
    case TextureKind::EmissiveSrgb:
        mipOpts.isSrgb = true;
        targetFormat = (profile == CompressionProfile::Bc1)
            ? Surface::FMT_BC1_SRGB
            : Surface::FMT_BC7_SRGB;
        break;
    case TextureKind::HeightUnorm:
        targetFormat = Surface::FMT_BC4_UNORM;
        break;
    }

    const auto mips = GenerateMipChain(image, mipOpts);
    std::vector<std::uint8_t> ktxBytes;
    if (!EncodeKtx2FromMipChain(mips, targetFormat, workerThreads, ktxBytes, outStats, error))
        return false;

    std::error_code ec;
    if (outPath.has_parent_path())
        std::filesystem::create_directories(outPath.parent_path(), ec);
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        error = "Could not open KTX2 output file: " + outPath.u8string();
        return false;
    }
    out.write(reinterpret_cast<const char*>(ktxBytes.data()), static_cast<std::streamsize>(ktxBytes.size()));
    out.close();
    if (!out)
    {
        error = "Failed writing KTX2 output file: " + outPath.u8string();
        return false;
    }
    return true;
}

} // namespace Aurora::Ingest
