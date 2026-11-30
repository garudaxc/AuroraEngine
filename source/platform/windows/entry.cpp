#include "NamedPipe.h"

#include "Core/Application.h"
#include "Core/Log.h"
#include "Core/Timer.h"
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
    const WindowsApplicationOptions* Options = nullptr;
};

static CScreenWindows GMainScreen;

HWND GetHWNDFromScreen(CScreen* screen)
{
    return static_cast<CScreenWindows*>(screen)->MainHWnd;
}

void WindowsInputWndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

static LRESULT CALLBACK WndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_CLOSE:
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;

    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED)
        {
            GMainScreen.Minimized = true;
        }
        else if (wParam == SIZE_RESTORED || wParam == SIZE_MAXIMIZED)
        {
            GMainScreen.Minimized = false;
            GMainScreen.ResizePending = true;
        }
        return 0;
    }

    if (GMainScreen.Options && GMainScreen.Options->handleMessage
        && GMainScreen.Options->handleMessage(window, message, wParam, lParam))
    {
        return 0;
    }

    if (IRenderDevice::Initialized())
    {
        if (ImGui_ImplWin32_WndProcHandler(window, message, wParam, lParam))
        {
            return 1;
        }
        if (ImGui::GetCurrentContext())
        {
            const auto& io = ImGui::GetIO();
            const bool mouse = message >= WM_MOUSEFIRST && message <= WM_MOUSELAST;
            const bool keyboard = message >= WM_KEYFIRST && message <= WM_KEYLAST;
            if ((mouse && io.WantCaptureMouse) || (keyboard && io.WantCaptureKeyboard))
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
    RECT frame{0, 0, options.width, options.height};
    if (!AdjustWindowRect(&frame, style, FALSE))
    {
        return false;
    }

    GMainScreen.MainHWnd = CreateWindowExW(WS_EX_APPWINDOW, windowClass, options.title, style,
        CW_USEDEFAULT, CW_USEDEFAULT, frame.right - frame.left, frame.bottom - frame.top,
        nullptr, nullptr, instance, nullptr);
    if (!GMainScreen.MainHWnd)
    {
        return false;
    }

    RECT client{};
    GetClientRect(GMainScreen.MainHWnd, &client);
    GMainScreen.mScreenSize = RectSize(client.right - client.left, client.bottom - client.top);
    GMainScreen.ResizePending = false;
    if (!options.captureFrame)
    {
        ShowWindow(GMainScreen.MainHWnd, SW_SHOW);
        UpdateWindow(GMainScreen.MainHWnd);
    }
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
                && GActiveRendererType == RendererType::DirectX11)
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
        app.OnUpdate(elapsed);
        if (namedPipe)
            namedPipe->DispatchPendingRequest();
        app.OnRender();
        if (!engine.RenderOneFrame(elapsed))
        {
            return EXIT_FAILURE;
        }
    }
}

int RunWindowsApplication(const char* commandLine, const WindowsApplicationOptions& options)
{
    if (!CreateCanvas(options))
    {
        OutputDebugStringA("GaEngine: failed to create the main Win32 window.\n");
        return EXIT_FAILURE;
    }

    GMainScreen.Options = &options;
    std::unique_ptr<Engine> engine(Engine::Create());
    engine->mCommandLine = commandLine;

    int result = EXIT_FAILURE;
    if (engine->Init(&GMainScreen))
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
            app->OnShutdownApp();
        }
        else
        {
            GLog->Error("No application registered.");
        }
    }

    engine.reset();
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
