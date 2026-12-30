#pragma once

#include "System/Platform.h"
#include "Render/RHI/Renderer.h"
#include <Windows.h>
#include <filesystem>
#include <functional>

namespace Aurora
{

HWND    GetHWNDFromScreen(CScreen* InScreen);
UINT    GetWindowDpi(HWND window);

struct NamedPipeOptions;
class AgentServer;

struct AgentPipeOptions
{
    std::wstring name;
    AgentServer* server = nullptr;
};

struct WindowsApplicationOptions
{
    const wchar_t* title = L"Aurora";
    int width = 1200;
    int height = 800;
    std::function<bool()> captureFrame;
    std::function<bool(HWND, UINT, WPARAM, LPARAM)> handleMessage;
    const NamedPipeOptions* namedPipe = nullptr;
    const AgentPipeOptions* agentPipe = nullptr;
    bool headless = false;
    bool perMonitorDpi = false;
    // Consume keyboard or mouse messages after the GUI backend and before engine input dispatch.
    std::function<bool(UINT, WPARAM)> captureInput;
    std::optional<RendererType> rendererOverride;
    std::filesystem::path startupProfileOutput;
    bool exitAfterFirstFrame = false;
    bool renderDoc = false;
};

// A capture callback runs after drawing the first frame, before presenting it.
int RunWindowsApplication(const char* commandLine, const WindowsApplicationOptions& options = {});

void SetRelativeMouseMode(bool enabled);
bool IsRelativeMouseMode();

} // namespace Aurora
