#include "DX11/GuiDX11.h"
#include "DX11/DX11Internal.h"
#include "Core/Profiler.h"
#include "Core/StartupProfiler.h"
#include "Render/RHI/Renderer.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "PlatformWin.h"

namespace Aurora
{

static ImGuiContext* context = nullptr;

bool EnableDx11Gui(CScreen* screen)
{
    IMGUI_CHECKVERSION();
    context = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    if (!ImGui_ImplWin32_Init(GetHWNDFromScreen(screen)))
    {
        ImGui::DestroyContext(context);
        context = nullptr;
        return false;
    }
    if (!ImGui_ImplDX11_Init(GetDX11Device(), GetDX11ImmediateContext()))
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

void Dx11GuiNewFrame()
{
    if (!context)
        return;
    if (!ImGui::GetIO().Fonts->IsBuilt())
    {
        GA_STARTUP_SCOPE("ui.upload_font_atlas", "ui");
        ImGui_ImplDX11_NewFrame();
    }
    else
    {
        ImGui_ImplDX11_NewFrame();
    }
    ImGui_ImplWin32_NewFrame();
    uint width = 0, height = 0;
    GRenderDevice->GetFrameBufferSize(width, height);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
    ImGui::NewFrame();
}

void Dx11GuiRender()
{
    if (!context)
        return;
    ImGui::Render();
    ImDrawData* drawData = ImGui::GetDrawData();
    if (drawData && Profiler::Get().IsCapturing())
    {
        std::uint32_t uiDraws = 0;
        for (int n = 0; n < drawData->CmdListsCount; ++n)
            uiDraws += static_cast<std::uint32_t>(drawData->CmdLists[n]->CmdBuffer.Size);
        Profiler::Get().RecordUiDrawStats(uiDraws,
            static_cast<std::uint64_t>(drawData->TotalIdxCount) / 3u,
            static_cast<std::uint64_t>(drawData->TotalVtxCount));
    }
    ImGui_ImplDX11_RenderDrawData(drawData);
}

void Dx11GuiCleanup()
{
    if (!context)
        return;
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext(context);
    context = nullptr;
}

} // namespace Aurora
