#pragma once

#include "Render/RHI/FrameReadback.h"

namespace Aurora
{

using Dx11Frame = FramePixels;

// Capture the back buffer after drawing and before Present.
bool ReadDx11Frame(Dx11Frame& frame);

} // namespace Aurora
