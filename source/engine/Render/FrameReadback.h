#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Aurora
{

struct FramePixels
{
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;
};

bool ReadRenderFrame(FramePixels& frame);
bool SaveFramePixelsPng(FramePixels& image, const std::filesystem::path& output, std::string& error);

} // namespace Aurora
