#include "DX11/GuiDX11.h"
#include "Render/Gui.h"
#include "Render/Renderer.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "PlatformWin.h"

#include <d3d11.h>

namespace Aurora
{

extern ID3D11Device* D3D11Device;
extern ID3D11DeviceContext* ImmediateContext;

static ImGuiContext* context = nullptr;

bool EnableDx11Gui(CScreen* screen)
{
    IMGUI_CHECKVERSION();
    context = ImGui::CreateContext();
    if (!ImGui_ImplWin32_Init(GetHWNDFromScreen(screen)))
    {
        ImGui::DestroyContext(context);
        context = nullptr;
        return false;
    }
    if (!ImGui_ImplDX11_Init(D3D11Device, ImmediateContext))
    {
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(context);
        context = nullptr;
        return false;
    }
    return true;
}

void InvalidateDx11GuiDeviceObjects()
{
    if (context)
        ImGui_ImplDX11_InvalidateDeviceObjects();
}

void GuiInit(CScreen*)
{
    // The viewer enables the GUI only for its interactive window.
}

void GuiNewFrame()
{
    if (!context)
        return;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    uint width = 0, height = 0;
    GRenderDevice->GetFrameBufferSize(width, height);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
    ImGui::NewFrame();
}

void GuiRender()
{
    if (!context)
        return;
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

void GuiCleanup()
{
    if (!context)
        return;
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext(context);
    context = nullptr;
}

} // namespace Aurora
