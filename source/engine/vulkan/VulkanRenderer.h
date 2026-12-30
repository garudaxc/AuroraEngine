#pragma once

#include "Render/RHI/FrameReadback.h"

namespace Aurora
{

class CScreen;
bool ReadVulkanFrame(FramePixels& frame);
bool EnableVulkanGui(CScreen* screen);
void VulkanGuiNewFrame();
void VulkanGuiRender();
void VulkanGuiCleanup();

} // namespace Aurora
