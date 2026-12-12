#pragma once

#include "imgui.h"

namespace Aurora
{

class CScreen;
bool EnableGui(CScreen* InScreen);
void InvalidateGuiDeviceObjects();
void GuiInit(CScreen* InScreen);
void GuiNewFrame();
void GuiRender();
void GuiCleanup();

}  // namespace Aurora
