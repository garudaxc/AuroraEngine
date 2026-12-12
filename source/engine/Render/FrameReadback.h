#pragma once

#include <cstdint>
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

} // namespace Aurora
