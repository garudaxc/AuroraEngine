#pragma once

#if defined(__ANDROID__)

namespace Aurora
{
class CScreen;
void GuiInit(CScreen* InScreen);
void GuiNewFrame();
void GuiRender();
void GuiCleanup();
}

#else

#include "imgui.h"

namespace Aurora
{
    bool EnableGui(class CScreen* InScreen);
    void InvalidateGuiDeviceObjects();
    void GuiInit(class CScreen* InScreen);
    void GuiNewFrame();
    void GuiRender();
    void GuiCleanup();
}

#endif
