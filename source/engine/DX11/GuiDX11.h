#pragma once

namespace Aurora
{

class CScreen;
bool EnableDx11Gui(CScreen* screen);
void InvalidateDx11GuiDeviceObjects();
void Dx11GuiNewFrame();
void Dx11GuiRender();
void Dx11GuiCleanup();

} // namespace Aurora
