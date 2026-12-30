#include "NamedPipe.h"
#include "RenderDocWin.h"

#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CheckpointRegistry.h"
#include "Core/CmdSystem.h"
#include "Core/InspectHub.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/FrameCapture.h"
#include "Core/SimulationControl.h"
#include "Core/StartupProfiler.h"
#include "Core/Timer.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/RHI/Gui.h"
#include "Resource/AssetValidation.h"
#include "Scene/Input.h"
#include "Scene/InputInjector.h"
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
    if (message == WM_KEYDOWN && wParam == VK_F12 && !(lParam & (1 << 30)) && RenderDocWin::OnHotkey())
        return 0;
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
    if (!options.captureFrame && !options.headless)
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

static const char* RendererTypeName(RendererType type)
{
    switch (type)
    {
    case RendererType::DirectX11: return "dx11";
    case RendererType::Vulkan: return "vulkan";
    case RendererType::OpenGL: return "opengl";
    }
    return "unknown";
}

static bool ExecuteSingleFrame(Engine& engine, Application& app, float dt, NamedPipeServer* dispatchPipe)
{
    RenderDocWin::Frame capture;
    Profiler& profiler = Profiler::Get();
    profiler.BeginFrame();
    bool frameOk = true;
    {
        GA_PROFILE_SCOPE_CAT("Frame", ProfileCategory::Frame);
        {
            GA_PROFILE_SCOPE_CAT("App::OnUpdate", ProfileCategory::Update);
            InputInjector::Get().TickFrame(GEventDisPatcher);
            app.OnUpdate(dt);
        }
        if (dispatchPipe)
            dispatchPipe->DispatchPendingRequest();
        {
            GA_PROFILE_SCOPE_CAT("App::OnRender", ProfileCategory::Render);
            app.OnRender();
        }
        frameOk = engine.RenderOneFrame(dt);
    }
    capture.Finish(frameOk);
    if (GRenderDevice)
    {
        const PresentationStats ps = GRenderDevice->GetPresentationStats();
        profiler.SetPresentationStats(ps.queued, ps.skipped);
    }
    profiler.EndFrame();
    SimulationControl::Get().RecordAdvancedFrame(dt);
    return frameOk;
}

static bool CaptureCurrentFrame(Engine& engine, Application& app, FramePixels& outPixels,
    bool includeUi, std::string& error)
{
    if (!GRenderDevice)
    {
        error = "Render device is not available.";
        return false;
    }

    Profiler& profiler = Profiler::Get();
    profiler.BeginFrame();
    FrameCapture::Kind("capture");
    bool captured = false;
    {
        GA_PROFILE_SCOPE_CAT("Frame", ProfileCategory::Frame);
        {
            GA_PROFILE_SCOPE_CAT("App::OnRender", ProfileCategory::Render);
            app.OnRender();
        }
        if (includeUi)
        {
            {
                GA_PROFILE_SCOPE_CAT("GuiRender", ProfileCategory::UI);
                GuiRender();
            }
            GRenderDevice->FinishFrame();
            captured = ReadRenderFrame(outPixels);
        }
        else
        {
            GRenderDevice->FinishFrame();
            captured = ReadRenderFrame(outPixels);
            {
                GA_PROFILE_SCOPE_CAT("GuiRender", ProfileCategory::UI);
                GuiRender();
            }
        }
        if (!GRenderDevice->Present())
        {
            if (error.empty())
                error = "Present failed after frame capture.";
            captured = false;
        }
    }
    if (GRenderDevice)
    {
        const PresentationStats ps = GRenderDevice->GetPresentationStats();
        profiler.SetPresentationStats(ps.queued, ps.skipped);
    }
    profiler.EndFrame();
    if (!captured && error.empty())
        error = "Frame readback failed.";
    (void)engine;
    return captured;
}

static nlohmann::json WindowsAgentHostInfo(bool headless)
{
    // PID alone is reusable. Bind saved CLI sessions to this process lifetime.
    static const DWORD pid = GetCurrentProcessId();
    static const std::string sessionId = []() {
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
            GetSystemTimeAsFileTime(&created);
        const auto ticks = (static_cast<ULONGLONG>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        return std::to_string(pid) + "-" + std::to_string(ticks);
    }();
    uint width = 0, height = 0;
    if (GRenderDevice)
        GRenderDevice->GetFrameBufferSize(width, height);
    return nlohmann::json{
        {"platform", "windows"},
        {"pid", pid},
        {"session_id", sessionId},
        {"max_request_bytes", NamedPipeServer::MaxRequestBytes},
        {"renderer", RendererTypeName(GActiveRendererType)},
        {"width", width},
        {"height", height},
        {"headless", headless},
        {"minimized", GMainScreen.Minimized},
        {"device_generation", GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0},
    };
}

static int EngineLoop(Engine& engine, Application& app, NamedPipeServer* namedPipe,
    AgentServer* agentServer, const WindowsApplicationOptions& options)
{
    const bool headless = options.headless;
    Timer& timer = *engine.GetTimer();
    bool pausedForMinimize = false;
    bool hasRenderedInitialFrame = false;
    bool startupFinalized = false;

    auto finalizeStartup = [&]() -> bool {
        if (startupFinalized)
            return false;
        startupFinalized = true;
        StartupProfiler::Get().MarkFirstFrameComplete();
        if (!options.startupProfileOutput.empty())
        {
            std::string writeError;
            if (!StartupProfiler::Get().WriteJsonFile(options.startupProfileOutput, writeError))
            {
                if (GLog)
                    GLog->Warning("Startup profile export failed: %s", writeError.c_str());
                std::fprintf(stderr, "warning: startup profile export failed: %s\n", writeError.c_str());
            }
        }
        return options.exitAfterFirstFrame;
    };

    struct AgentHooksGuard
    {
        AgentServer* server = nullptr;
        ~AgentHooksGuard()
        {
            if (server)
            {
                InputInjector::Get().Reset(GEventDisPatcher);
                RenderDocWin::Detach(*server);
                server->ClearHostHooks();
            }
        }
    } hooksGuard{agentServer};

    ScopedInspectNode engineInspect;
    ScopedInspectNode simInspect;
    ScopedInspectNode startupInspect;
    ScopedCheckpointProvider simCheckpoint;

    if (agentServer)
    {
        RenderDocWin::Attach(*agentServer);
        AgentHostHooks hooks;
        hooks.stepOneFrame = [&](float dt) -> bool {
            if (GMainScreen.Minimized && !headless)
                return false;
            const bool ok = ExecuteSingleFrame(engine, app, dt, nullptr);
            hasRenderedInitialFrame = hasRenderedInitialFrame || ok;
            return ok;
        };
        hooks.captureFrame = [&](FramePixels& outPixels, bool includeUi, std::string& error) -> bool {
            return CaptureCurrentFrame(engine, app, outPixels, includeUi, error);
        };
        hooks.savePng = [](FramePixels& pixels, const std::filesystem::path& output, std::string& error) -> bool {
            return SaveFramePixelsPng(pixels, output, error);
        };
        hooks.requestQuit = []() {
            PostQuitMessage(0);
        };
        hooks.queryHostInfo = [headless]() { return WindowsAgentHostInfo(headless); };
        hooks.queryViewportSize = []() -> std::pair<int, int> {
            uint width = 0, height = 0;
            if (GRenderDevice)
                GRenderDevice->GetFrameBufferSize(width, height);
            return {static_cast<int>(width), static_cast<int>(height)};
        };
        hooks.renderDiagnosticFrame = [&](std::string& error) -> bool {
            if (!GRenderDevice)
            {
                error = "Render device is not available.";
                return false;
            }
            Profiler& profiler = Profiler::Get();
            profiler.BeginFrame();
            FrameCapture::Kind("refresh");
            bool ok = true;
            {
                GA_PROFILE_SCOPE_CAT("Frame", ProfileCategory::Frame);
                {
                    GA_PROFILE_SCOPE_CAT("App::OnRender", ProfileCategory::Render);
                    app.OnRender();
                }
                ok = engine.RenderOneFrame(0.0f);
            }
            if (GRenderDevice)
            {
                const PresentationStats ps = GRenderDevice->GetPresentationStats();
                profiler.SetPresentationStats(ps.queued, ps.skipped);
            }
            profiler.EndFrame();
            if (!ok)
                error = "Diagnostic render frame failed.";
            return ok;
        };
        hooks.validateAsset = [](std::string_view kind, const nlohmann::json& doc,
            const std::string& rawText, const std::filesystem::path& baseDir, bool tileable) -> nlohmann::json {
            if (kind == "texture_graph")
                return ValidateTextureGraphJson(rawText, tileable).ToJson();
            return ValidateScenePresetJson(doc, baseDir).ToJson();
        };
        hooks.patchAsset = [](const std::filesystem::path& filePath, std::string_view kind,
            const nlohmann::json& opsJson, bool dryRun, nlohmann::json& outResult, std::string& error) -> bool {
            std::vector<AssetPatchOp> ops;
            ops.reserve(opsJson.size());
            for (const auto& item : opsJson)
            {
                if (!item.is_object() || !item.contains("op") || !item["op"].is_string() ||
                    !item.contains("path") || !item["path"].is_string())
                {
                    error = "Each patch op requires string 'op' and 'path'.";
                    return false;
                }
                AssetPatchOp op;
                op.op = item["op"].get<std::string>();
                op.path = item["path"].get<std::string>();
                if (item.contains("value"))
                    op.value = item["value"];
                ops.push_back(std::move(op));
            }
            return AssetPatchJournal::Get().PatchJsonFile(filePath, kind, ops, dryRun, outResult, error);
        };
        hooks.rollbackAsset = [](std::string_view token, nlohmann::json& outResult, std::string& error) -> bool {
            return AssetPatchJournal::Get().Rollback(token, outResult, error);
        };
        hooks.eventDispatcher = GEventDisPatcher;
        agentServer->SetHostHooks(std::move(hooks));

        engineInspect = ScopedInspectNode(InspectHub::Get(), "engine", "Engine runtime and active render device info.",
            [headless](AgentDetailLevel) { return WindowsAgentHostInfo(headless); });
        simInspect = ScopedInspectNode(InspectHub::Get(), "simulation", "Simulation clock, frame index, and seed.",
            [](AgentDetailLevel) -> nlohmann::json {
                const auto snap = SimulationControl::Get().Snapshot();
                return nlohmann::json{
                    {"mode", snap.mode == SimulationMode::Paused ? "paused" : "realtime"},
                    {"frame_index", snap.frameIndex},
                    {"total_sim_time", snap.totalSimTime},
                    {"fixed_dt", snap.fixedDt},
                    {"time_scale", snap.timeScale},
                    {"random_seed", snap.randomSeed},
                };
            });
        startupInspect = ScopedInspectNode(InspectHub::Get(), "startup", "Startup timing milestones and hotspots.",
            [](AgentDetailLevel detail) -> nlohmann::json {
                return StartupProfiler::Get().ToJson(detail == AgentDetailLevel::Full);
            });
        simCheckpoint = ScopedCheckpointProvider(CheckpointRegistry::Get(), "simulation",
            CheckpointProvider{
                []() -> nlohmann::json {
                    const auto snap = SimulationControl::Get().Snapshot();
                    return nlohmann::json{
                        {"paused", snap.mode == SimulationMode::Paused},
                        {"fixed_dt", snap.fixedDt},
                        {"time_scale", snap.timeScale},
                        {"random_seed", snap.randomSeed},
                    };
                },
                [](const nlohmann::json& data, std::string& error) -> bool {
                    if (!data.is_object())
                    {
                        error = "Expected object for simulation checkpoint.";
                        return false;
                    }
                    SimulationControl& sim = SimulationControl::Get();
                    if (data.value("paused", false))
                        sim.Pause();
                    else
                        sim.Resume();
                    sim.SetFixedDt(data.value("fixed_dt", 0.0f));
                    sim.SetTimeScale(data.value("time_scale", 1.0f));
                    sim.SetRandomSeed(data.value("random_seed", 0u));
                    return true;
                },
            });
    }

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
            if (namedPipe)
            {
                if (!namedPipe->DispatchPendingRequest())
                    Sleep(5);
            }
            else
            {
                WaitMessage();
            }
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
            if (namedPipe)
            {
                if (!namedPipe->DispatchPendingRequest())
                    Sleep(5);
            }
            else
            {
                Sleep(100);
            }
            continue;
        }

        const float rawElapsed = timer.GetElapsedTime();
        if (app.NeedsResourceFrame())
        {
            auto& profiler = Profiler::Get();
            profiler.BeginFrame();
            app.OnResourceFrame();
            app.OnRender();
            const bool ok = engine.RenderOneFrame(0.0f);
            profiler.EndFrame();
            if (!ok) return EXIT_FAILURE;
            if (namedPipe) namedPipe->DispatchPendingRequest();
            if (!app.NeedsResourceFrame())
            {
                timer.GetElapsedTime(); // Exclude the final upload/commit from the next step.
                if (!hasRenderedInitialFrame)
                {
                    hasRenderedInitialFrame = true;
                    if (finalizeStartup()) return EXIT_SUCCESS;
                }
            }
            continue;
        }
        float simDt = 0.0f;
        if (!SimulationControl::Get().TryAdvanceRealtimeFrame(rawElapsed, simDt))
        {
            if (!hasRenderedInitialFrame)
            {
                bool ok = false;
                {
                    GA_STARTUP_MARK("first_frame_begin");
                    GA_STARTUP_SCOPE("first_frame", "frame");
                    ok = ExecuteSingleFrame(engine, app, 0.0f, nullptr);
                }
                if (!ok)
                    return EXIT_FAILURE;
                hasRenderedInitialFrame = true;
                if (finalizeStartup())
                    return EXIT_SUCCESS;
            }
            if (namedPipe)
            {
                if (!namedPipe->DispatchPendingRequest())
                    Sleep(5);
            }
            else
            {
                Sleep(5);
            }
            continue;
        }

        bool frameOk = false;
        if (!hasRenderedInitialFrame)
        {
            {
                GA_STARTUP_MARK("first_frame_begin");
                GA_STARTUP_SCOPE("first_frame", "frame");
                frameOk = ExecuteSingleFrame(engine, app, simDt, agentServer ? nullptr : namedPipe);
            }
            hasRenderedInitialFrame = true;
            if (frameOk && finalizeStartup())
                return EXIT_SUCCESS;
        }
        else
        {
            frameOk = ExecuteSingleFrame(engine, app, simDt, agentServer ? nullptr : namedPipe);
        }
        if (agentServer && namedPipe)
            namedPipe->DispatchPendingRequest();
        if (!frameOk)
        {
            return EXIT_FAILURE;
        }
    }
}

int RunWindowsApplication(const char* commandLine, const WindowsApplicationOptions& options)
{
    if (!RenderDocWin::Initialize(options.renderDoc))
        return EXIT_FAILURE;
    RegisterEngineCVars();
    if (auto* application = Application::GetCurrentApplication())
        application->OnConfigureStartup();

    const ScopedWindowDpi dpi(options.perMonitorDpi);
    GMainScreen.Options = &options;
    bool canvasCreated = false;
    {
        GA_STARTUP_SCOPE("window.create", "platform");
        canvasCreated = CreateCanvas(options);
    }
    if (!canvasCreated)
    {
        GMainScreen.Options = nullptr;
        OutputDebugStringA("GaEngine: failed to create the main Win32 window.\n");
        return EXIT_FAILURE;
    }
    GA_STARTUP_MARK("window_created");

    std::unique_ptr<Engine> engine(Engine::Create());
    engine->mCommandLine = commandLine;

    int result = EXIT_FAILURE;
    bool engineInitialized = false;
    {
        GA_STARTUP_SCOPE("engine.init", "engine");
        engineInitialized = engine->Init(&GMainScreen, options.rendererOverride);
    }
    if (engineInitialized)
    {
        GA_STARTUP_MARK("engine_init_done");
        StartupProfiler::Get().SetMetadata("renderer", RendererTypeName(GActiveRendererType));
        StartupProfiler::Get().SetMetadata("headless", options.headless);
        StartupProfiler::Get().SetMetadata("mode", options.captureFrame ? "render" : "preview");

        Application* app = Application::GetCurrentApplication();
        if (app)
        {
            bool appInitialized = false;
            {
                GA_STARTUP_SCOPE("app.init", "app");
                appInitialized = app->OnInitApp();
            }
            if (appInitialized)
            {
                GA_STARTUP_MARK("app_init_done");
                if (options.captureFrame)
                {
                    {
                        GA_STARTUP_MARK("first_frame_begin");
                        GA_STARTUP_SCOPE("first_frame", "frame");
                        app->OnRender();
                        result = options.captureFrame() ? EXIT_SUCCESS : EXIT_FAILURE;
                    }
                    StartupProfiler::Get().MarkFirstFrameComplete();
                    if (!options.startupProfileOutput.empty())
                    {
                        std::string writeError;
                        if (!StartupProfiler::Get().WriteJsonFile(options.startupProfileOutput, writeError))
                        {
                            if (GLog)
                                GLog->Warning("Startup profile export failed: %s", writeError.c_str());
                            std::fprintf(stderr, "warning: startup profile export failed: %s\n", writeError.c_str());
                        }
                    }
                }
                else if (options.agentPipe)
                {
#if GA_ENABLE_AGENT_RUNTIME
                    AgentServer& server = options.agentPipe->server ? *options.agentPipe->server : GetAgentServer();
                    NamedPipeOptions pipeOptions;
                    pipeOptions.name = options.agentPipe->name;
                    pipeOptions.handleEnvelope = [&](const nlohmann::json& request) {
                        return server.DispatchEnvelope(request);
                    };
                    NamedPipeServer pipe(pipeOptions);
                    const auto error = pipe.Start();
                    if (error.empty())
                        result = EngineLoop(*engine, *app, &pipe, &server, options);
                    else
                        GLog->Error("Agent named pipe startup failed: %s", error.c_str());
#else
                    GLog->Error("This build has the Agent runtime disabled.");
#endif
                }
                else if (options.namedPipe)
                {
                    NamedPipeServer pipe(*options.namedPipe);
                    const auto error = pipe.Start();
                    if (error.empty())
                        result = EngineLoop(*engine, *app, &pipe, nullptr, options);
                    else
                        GLog->Error("Named pipe startup failed: %s", error.c_str());
                }
                else
                {
                    result = EngineLoop(*engine, *app, nullptr, nullptr, options);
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
