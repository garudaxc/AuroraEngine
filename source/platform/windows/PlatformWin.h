#pragma once

#include "System/Platform.h"
#include <Windows.h>
#include <functional>

namespace Aurora
{

HWND    GetHWNDFromScreen(CScreen* InScreen);
UINT    GetWindowDpi(HWND window);

struct NamedPipeOptions;

struct WindowsApplicationOptions
{
    const wchar_t* title = L"Aurora";
    int width = 1200;
    int height = 800;
    std::function<bool()> captureFrame;
    std::function<bool(HWND, UINT, WPARAM, LPARAM)> handleMessage;
    const NamedPipeOptions* namedPipe = nullptr;
    bool perMonitorDpi = false;
};

// A capture callback runs after drawing the first frame, before presenting it.
int RunWindowsApplication(const char* commandLine, const WindowsApplicationOptions& options = {});

} // namespace Aurora
