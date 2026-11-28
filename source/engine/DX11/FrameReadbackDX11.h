#pragma once

#include <cstdint>
#include <vector>

namespace Aurora
{

struct Dx11Frame
{
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;
};

// Capture the back buffer after drawing and before Present.
bool ReadDx11Frame(Dx11Frame& frame);

} // namespace Aurora
