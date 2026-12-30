#include "Render/RHI/FrameReadback.h"

#include <zlib.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <vector>

namespace Aurora
{
namespace
{

void WriteBigEndianU32(std::ostream& out, std::uint32_t value)
{
    const unsigned char bytes[4] = {
        static_cast<unsigned char>((value >> 24) & 0xFFu),
        static_cast<unsigned char>((value >> 16) & 0xFFu),
        static_cast<unsigned char>((value >> 8) & 0xFFu),
        static_cast<unsigned char>(value & 0xFFu),
    };
    out.write(reinterpret_cast<const char*>(bytes), 4);
}

void WriteChunk(std::ostream& out, const char type[4], const unsigned char* data, std::uint32_t length)
{
    WriteBigEndianU32(out, length);
    out.write(type, 4);
    if (length > 0 && data != nullptr)
    {
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(length));
    }

    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, reinterpret_cast<const Bytef*>(type), 4);
    if (length > 0 && data != nullptr)
    {
        crc = crc32(crc, reinterpret_cast<const Bytef*>(data), static_cast<uInt>(length));
    }
    WriteBigEndianU32(out, static_cast<std::uint32_t>(crc & 0xFFFFFFFFu));
}

} // namespace

bool SaveFramePixelsPng(FramePixels& image, const std::filesystem::path& output, std::string& error)
{
    const std::uint64_t width = image.width;
    const std::uint64_t height = image.height;
    if (width == 0 || height == 0)
    {
        error = "Invalid image dimensions for PNG encoding.";
        return false;
    }

    const std::uint64_t rowBytes = width * 4ull;
    const std::uint64_t expectedBytes = rowBytes * height;
    if (image.rgba.size() < expectedBytes)
    {
        error = "RGBA pixel buffer is smaller than width * height * 4.";
        return false;
    }

    const std::uint64_t rawStride = rowBytes + 1ull;
    const std::uint64_t rawTotal = rawStride * height;
    if (rawTotal > static_cast<std::uint64_t>(std::numeric_limits<uLong>::max()) ||
        rawTotal > 512ull * 1024ull * 1024ull)
    {
        error = "Image too large for in-memory PNG encoding.";
        return false;
    }

    // Do NOT mutate image.rgba in place; keep RGBA byte order intact.
    std::vector<unsigned char> scanlines(static_cast<std::size_t>(rawTotal));
    for (std::uint64_t y = 0; y < height; ++y)
    {
        unsigned char* dst = scanlines.data() + static_cast<std::size_t>(y * rawStride);
        dst[0] = 0; // Filter type 0 (None)
        const unsigned char* src = image.rgba.data() + static_cast<std::size_t>(y * rowBytes);
        std::memcpy(dst + 1, src, static_cast<std::size_t>(rowBytes));
    }

    uLongf compressedLen = compressBound(static_cast<uLong>(scanlines.size()));
    std::vector<unsigned char> compressed(static_cast<std::size_t>(compressedLen));
    const int zStatus = compress2(
        compressed.data(),
        &compressedLen,
        scanlines.data(),
        static_cast<uLong>(scanlines.size()),
        Z_BEST_SPEED);
    if (zStatus != Z_OK)
    {
        error = "zlib compress2 failed with code " + std::to_string(zStatus);
        return false;
    }

    if (output.has_parent_path())
    {
        std::error_code ec;
        std::filesystem::create_directories(output.parent_path(), ec);
        if (ec)
        {
            error = "Failed to create PNG output directory: " + ec.message();
            return false;
        }
    }

    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        error = "Failed to open PNG output file for writing: " + output.u8string();
        return false;
    }

    static constexpr unsigned char kPngSignature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    out.write(reinterpret_cast<const char*>(kPngSignature), sizeof(kPngSignature));

    unsigned char ihdr[13]{};
    ihdr[0] = static_cast<unsigned char>((image.width >> 24) & 0xFFu);
    ihdr[1] = static_cast<unsigned char>((image.width >> 16) & 0xFFu);
    ihdr[2] = static_cast<unsigned char>((image.width >> 8) & 0xFFu);
    ihdr[3] = static_cast<unsigned char>(image.width & 0xFFu);
    ihdr[4] = static_cast<unsigned char>((image.height >> 24) & 0xFFu);
    ihdr[5] = static_cast<unsigned char>((image.height >> 16) & 0xFFu);
    ihdr[6] = static_cast<unsigned char>((image.height >> 8) & 0xFFu);
    ihdr[7] = static_cast<unsigned char>(image.height & 0xFFu);
    ihdr[8] = 8; // Bit depth
    ihdr[9] = 6; // Color type: RGBA
    ihdr[10] = 0; // Compression: deflate
    ihdr[11] = 0; // Filter: adaptive
    ihdr[12] = 0; // Interlace: none

    WriteChunk(out, "IHDR", ihdr, sizeof(ihdr));
    WriteChunk(out, "IDAT", compressed.data(), static_cast<std::uint32_t>(compressedLen));
    WriteChunk(out, "IEND", nullptr, 0);

    if (!out.good())
    {
        error = "Failed while writing PNG output file: " + output.u8string();
        return false;
    }
    return true;
}

} // namespace Aurora
