#include "NamedPipe.h"

#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/Timer.h"
#include "Scene/Input.h"
#include "System/Platform.h"
#include "PlatformWin.h"
#include "imgui.h"

#include <memory>

IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace Aurora
{

class CScreenWindows : public CScreen
{
public:
    CScreenWindows()
    {
        CPlatform::MainScreen = this;
    }

    HWND MainHWnd = nullptr;
    bool Minimized = false;
    bool ResizePending = false;
    bool RelativeMouseMode = false;
    bool CursorHidden = false;
    bool RawMouseRegistered = false;
    const WindowsApplicationOptions* Options = nullptr;
};

static CScreenWindows GMainScreen;

static void UpdateClipCursorRect()
{
    if (!GMainScreen.RelativeMouseMode || !GMainScreen.MainHWnd)
        return;
    RECT rect{};
    if (GetClientRect(GMainScreen.MainHWnd, &rect))
    {
        POINT tl{rect.left, rect.top};
        POINT br{rect.right, rect.bottom};
        ClientToScreen(GMainScreen.MainHWnd, &tl);
        ClientToScreen(GMainScreen.MainHWnd, &br);
        RECT clip{tl.x, tl.y, br.x, br.y};
        ClipCursor(&clip);
    }
}

static void ResetMouseCaptureAndGuiButtons(HWND hwnd)
{
    if (hwnd && ::GetCapture() == hwnd)
        ::ReleaseCapture();
    if (ImGui::GetCurrentContext())
    {
        auto& io = ImGui::GetIO();
        for (bool& down : io.MouseDown)
            down = false;
        io.MouseWheel = 0.0f;
        io.MouseWheelH = 0.0f;
    }
}

void SetRelativeMouseMode(bool enabled)
{
    if (GMainScreen.RelativeMouseMode == enabled)
        return;

    HWND hwnd = GMainScreen.MainHWnd;
    if (enabled)
    {
        if (!hwnd || GMainScreen.Minimized || GetForegroundWindow() != hwnd)
            return;
        if (!GMainScreen.RawMouseRegistered)
        {
            RAWINPUTDEVICE rid{};
            rid.usUsagePage = 0x01;
            rid.usUsage = 0x02;
            rid.dwFlags = 0;
            rid.hwndTarget = hwnd;
            if (RegisterRawInputDevices(&rid, 1, sizeof(rid)))
                GMainScreen.RawMouseRegistered = true;
        }
        GMainScreen.RelativeMouseMode = true;
        UpdateClipCursorRect();
        if (!GMainScreen.CursorHidden)
        {
            ::ShowCursor(FALSE);
            GMainScreen.CursorHidden = true;
        }
        ResetMouseCaptureAndGuiButtons(hwnd);
        if (ImGui::GetCurrentContext())
        {
            ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouse;
        }
    }
    else
    {
        GMainScreen.RelativeMouseMode = false;
        ClipCursor(nullptr);
        if (GMainScreen.CursorHidden)
        {
            ::ShowCursor(TRUE);
            GMainScreen.CursorHidden = false;
        }
        ResetMouseCaptureAndGuiButtons(hwnd);
        if (ImGui::GetCurrentContext())
        {
            ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
        }
    }
}

bool IsRelativeMouseMode()
{
    return GMainScreen.RelativeMouseMode;
}

HWND GetHWNDFromScreen(CScreen* screen)
{
    return static_cast<CScreenWindows*>(screen)->MainHWnd;
}

UINT GetWindowDpi(HWND window)
{
    static const auto getDpi = reinterpret_cast<decltype(&GetDpiForWindow)>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    const UINT dpi = getDpi ? getDpi(window) : 0;
    return dpi ? dpi : USER_DEFAULT_SCREEN_DPI;
}

class ScopedWindowDpi
{
    using SetContext = decltype(&SetThreadDpiAwarenessContext);

public:
    explicit ScopedWindowDpi(bool enabled)
    {
        if (!enabled)
            return;
        setContext_ = reinterpret_cast<SetContext>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
        if (setContext_)
        {
            previous_ = setContext_(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            if (!previous_)
                previous_ = setContext_(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
        }
    }

    ~ScopedWindowDpi()
    {
        if (previous_)
            setContext_(previous_);
    }

private:
    SetContext setContext_ = nullptr;
    DPI_AWARENESS_CONTEXT previous_ = nullptr;
};

void WindowsInputWndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

static LRESULT CALLBACK WndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_CLOSE:
    case WM_DESTROY:
        SetRelativeMouseMode(false);
        PostQuitMessage(0);
        return 0;

    case WM_KILLFOCUS:
        SetRelativeMouseMode(false);
        ResetMouseCaptureAndGuiButtons(window);
        if (GEventDisPatcher)
            GEventDisPatcher->NotifyFocusLost();
        break;

    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE)
        {
            SetRelativeMouseMode(false);
            ResetMouseCaptureAndGuiButtons(window);
            if (GEventDisPatcher)
                GEventDisPatcher->NotifyFocusLost();
        }
        break;

    case WM_CAPTURECHANGED:
        if (reinterpret_cast<HWND>(lParam) != window && ImGui::GetCurrentContext())
        {
            for (bool& down : ImGui::GetIO().MouseDown)
                down = false;
        }
        break;

    case WM_MOVE:
        if (GMainScreen.RelativeMouseMode)
            UpdateClipCursorRect();
        return 0;

    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED)
        {
            GMainScreen.Minimized = true;
            SetRelativeMouseMode(false);
        }
        else if (wParam == SIZE_RESTORED || wParam == SIZE_MAXIMIZED)
        {
            GMainScreen.Minimized = false;
            GMainScreen.ResizePending = true;
            if (GMainScreen.RelativeMouseMode)
                UpdateClipCursorRect();
        }
        return 0;

    case WM_DPICHANGED:
        if (GMainScreen.Options && GMainScreen.Options->perMonitorDpi)
        {
            const auto& rect = *reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            GMainScreen.ResizePending = true;
            return 0;
        }
        break;
    }

    if (GMainScreen.Options && GMainScreen.Options->handleMessage
        && GMainScreen.Options->handleMessage(window, message, wParam, lParam))
    {
        return 0;
    }

    if (IRenderDevice::Initialized())
    {
        if (message == WM_INPUT)
        {
            WindowsInputWndProc(window, message, wParam, lParam);
            return 0;
        }
        if (GMainScreen.RelativeMouseMode &&
            (message == WM_LBUTTONUP || message == WM_RBUTTONUP ||
             message == WM_MBUTTONUP || message == WM_XBUTTONUP) &&
            ::GetCapture() == window)
        {
            ::ReleaseCapture();
        }
        if (!GMainScreen.RelativeMouseMode && ImGui_ImplWin32_WndProcHandler(window, message, wParam, lParam))
        {
            return 1;
        }
        if (!GMainScreen.RelativeMouseMode && ImGui::GetCurrentContext())
        {
            const auto& io = ImGui::GetIO();
            const bool mouse = message >= WM_MOUSEFIRST && message <= WM_MOUSELAST;
            const bool keyboard = (message >= WM_KEYFIRST && message <= WM_KEYLAST);
            if ((mouse || keyboard) && GMainScreen.Options && GMainScreen.Options->captureInput &&
                GMainScreen.Options->captureInput(message, wParam))
                return 0;
            if ((mouse && io.WantCaptureMouse) || (keyboard && io.WantCaptureKeyboard))
                return 0;
        }
        else if (GMainScreen.Options && GMainScreen.Options->captureInput)
        {
            const bool mouse = message >= WM_MOUSEFIRST && message <= WM_MOUSELAST;
            const bool keyboard = (message >= WM_KEYFIRST && message <= WM_KEYLAST);
            if ((mouse || keyboard) && GMainScreen.Options->captureInput(message, wParam))
                return 0;
        }
        WindowsInputWndProc(window, message, wParam, lParam);
    }

    return DefWindowProcW(window, message, wParam, lParam);
}

static bool CreateCanvas(const WindowsApplicationOptions& options)
{
    const HINSTANCE instance = GetModuleHandle(nullptr);
    const wchar_t windowClass[] = L"Aurora Engine";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = windowClass;
    if (!RegisterClassExW(&wc))
    {
        return false;
    }

    constexpr DWORD style = WS_OVERLAPPEDWINDOW;
    constexpr DWORD extendedStyle = WS_EX_APPWINDOW;
    RECT frame{0, 0, options.width, options.height};
    if (!AdjustWindowRect(&frame, style, FALSE))
    {
        return false;
    }

    GMainScreen.MainHWnd = CreateWindowExW(extendedStyle, windowClass, options.title, style,
        CW_USEDEFAULT, CW_USEDEFAULT, frame.right - frame.left, frame.bottom - frame.top,
        nullptr, nullptr, instance, nullptr);
    if (!GMainScreen.MainHWnd)
    {
        return false;
    }

    if (options.perMonitorDpi)
    {
        static const auto adjustForDpi = reinterpret_cast<decltype(&AdjustWindowRectExForDpi)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi"));
        RECT dpiFrame{0, 0, options.width, options.height};
        if (adjustForDpi && adjustForDpi(&dpiFrame, style, FALSE, extendedStyle, GetWindowDpi(GMainScreen.MainHWnd)))
            SetWindowPos(GMainScreen.MainHWnd, nullptr, 0, 0, dpiFrame.right - dpiFrame.left, dpiFrame.bottom - dpiFrame.top,
                SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (!options.captureFrame)
    {
        ShowWindow(GMainScreen.MainHWnd, SW_SHOW);
        UpdateWindow(GMainScreen.MainHWnd);
    }
    RECT client{};
    GetClientRect(GMainScreen.MainHWnd, &client);
    GMainScreen.mScreenSize = RectSize(client.right - client.left, client.bottom - client.top);
    GMainScreen.ResizePending = false;
    return true;
}

static int EngineLoop(Engine& engine, Application& app, NamedPipeServer* namedPipe)
{
    Timer& timer = *engine.GetTimer();
    bool pausedForMinimize = false;

    for (;;)
    {
        MSG msg{};
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
            {
                return static_cast<int>(msg.wParam);
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        if (GMainScreen.Minimized)
        {
            if (!timer.IsStopped())
            {
                timer.Stop();
                pausedForMinimize = true;
            }
            WaitMessage();
            continue;
        }

        if (pausedForMinimize)
        {
            timer.Start();
            pausedForMinimize = false;
        }

        if (GMainScreen.ResizePending)
        {
            GMainScreen.ResizePending = false;
            RECT client{};
            GetClientRect(GMainScreen.MainHWnd, &client);
            const int width = client.right - client.left;
            const int height = client.bottom - client.top;
            const RectSize previous = GMainScreen.GetSize();
            if (width > 0 && height > 0 && (width != previous.Width || height != previous.Height)
                && (GActiveRendererType == RendererType::DirectX11 ||
                    GActiveRendererType == RendererType::Vulkan))
            {
                if (!engine.ResizeFrameBuffer(width, height))
                {
                    return EXIT_FAILURE;
                }
                GMainScreen.mScreenSize = RectSize(width, height);
                app.OnResizeFrameBuffer(width, height);
            }
        }

        if (timer.IsStopped())
        {
            Sleep(100);
            continue;
        }

        const float elapsed = timer.GetElapsedTime();
        Profiler& profiler = Profiler::Get();
        profiler.BeginFrame();
        bool frameOk = true;
        {
            GA_PROFILE_SCOPE_CAT("Frame", ProfileCategory::Frame);
            {
                GA_PROFILE_SCOPE_CAT("App::OnUpdate", ProfileCategory::Update);
                app.OnUpdate(elapsed);
            }
            if (namedPipe)
                namedPipe->DispatchPendingRequest();
            {
                GA_PROFILE_SCOPE_CAT("App::OnRender", ProfileCategory::Render);
                app.OnRender();
            }
            frameOk = engine.RenderOneFrame(elapsed);
        }
        if (GRenderDevice)
        {
            const PresentationStats ps = GRenderDevice->GetPresentationStats();
            profiler.SetPresentationStats(ps.queued, ps.skipped);
        }
        profiler.EndFrame();
        if (!frameOk)
        {
            return EXIT_FAILURE;
        }
    }
}

int RunWindowsApplication(const char* commandLine, const WindowsApplicationOptions& options)
{
    RegisterEngineCVars();
    if (auto* application = Application::GetCurrentApplication())
        application->OnConfigureStartup();

    const ScopedWindowDpi dpi(options.perMonitorDpi);
    GMainScreen.Options = &options;
    if (!CreateCanvas(options))
    {
        GMainScreen.Options = nullptr;
        OutputDebugStringA("GaEngine: failed to create the main Win32 window.\n");
        return EXIT_FAILURE;
    }

    std::unique_ptr<Engine> engine(Engine::Create());
    engine->mCommandLine = commandLine;

    int result = EXIT_FAILURE;
    if (engine->Init(&GMainScreen, options.rendererOverride))
    {
        Application* app = Application::GetCurrentApplication();
        if (app)
        {
            if (app->OnInitApp())
            {
                if (options.captureFrame)
                {
                    app->OnRender();
                    result = options.captureFrame() ? EXIT_SUCCESS : EXIT_FAILURE;
                }
                else if (options.namedPipe)
                {
                    NamedPipeServer pipe(*options.namedPipe);
                    const auto error = pipe.Start();
                    if (error.empty())
                        result = EngineLoop(*engine, *app, &pipe);
                    else
                        GLog->Error("Named pipe startup failed: %s", error.c_str());
                }
                else
                {
                    result = EngineLoop(*engine, *app, nullptr);
                }
            }
            else
            {
                GLog->Error("Application initialization failed.");
            }
            if (auto* renderer = engine->GetRenderer())
                renderer->PrepareForShutdown();
            app->OnShutdownApp();
        }
        else
        {
            GLog->Error("No application registered.");
        }
    }

    engine.reset();
    SetRelativeMouseMode(false);
    GMainScreen.Options = nullptr;
    DestroyWindow(GMainScreen.MainHWnd);
    GMainScreen.MainHWnd = nullptr;
    return result;
}

} // namespace Aurora

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR commandLine, int)
{
    return Aurora::RunWindowsApplication(commandLine);
}
