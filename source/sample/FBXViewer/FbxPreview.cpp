#include "FbxPreview.h"
#include "FbxPreviewController.h"
#include "FbxPreviewIpc.h"
#include "NamedPipe.h"

#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CheckpointRegistry.h"
#include "Core/CmdSystem.h"
#include "Core/InspectHub.h"
#include "PlatformWin.h"
#include "Render/FrameReadback.h"
#include "Render/Gui.h"
#include "Render/Renderer.h"
#include "Scene/Input.h"
#include "imgui.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <bitset>
#include <iostream>
#include <memory>
#include <optional>
#include <utility>

namespace FbxViewer
{
namespace
{

using namespace Aurora;
using Microsoft::WRL::ComPtr;
using nlohmann::json;

const ConsoleCommand PreviewShortcuts{"fbxviewer.shortcuts",
    "fbxviewer.shortcuts - Show FBXViewer viewport shortcuts.", [](const Arguments& args) -> CommandResult {
        if (args.NumArgs() != 1)
            return {false, {"Usage: fbxviewer.shortcuts"}};
        return {true, {"Ctrl+O: Open FBX", "Grave/tilde key: Toggle Console", "Tab: Toggle wireframe",
            "F/B/T/D/L/R: Align view", "Home: Fit model"}};
    }};

void ResolveWindowsShaderPaths(PreviewShaders& settings)
{
    if (!settings.pack.empty() || !settings.sourceRoot.empty())
        return;

    const auto directory = ExecutableDirectory();
    const bool isVulkan = IRenderDevice::GetActiveType() == RendererType::Vulkan;
    const auto adjacent = directory.empty() ? std::filesystem::path{} :
        directory / (isVulkan ? L"fbxviewer.vulkan.shaderpack" : L"fbxviewer.shaderpack");
    if (!adjacent.empty() && std::filesystem::exists(adjacent))
    {
        settings.pack = adjacent;
        return;
    }

    settings.sourceRoot = isVulkan
        ? (directory.empty() ? std::filesystem::path(L"fbxviewer.vulkan") : directory / L"fbxviewer.vulkan")
        : std::filesystem::path(GA_FBX_SHADER_ROOT);
}

HRESULT PickFbxFile(HWND window, std::filesystem::path& path)
{
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE)
        return apartment;
    struct Cleanup
    {
        HRESULT result;
        ~Cleanup() { if (SUCCEEDED(result)) CoUninitialize(); }
    } cleanup{apartment};

    ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(dialog.GetAddressOf()));
    if (FAILED(hr))
        return hr;
    FILEOPENDIALOGOPTIONS flags{};
    hr = dialog->GetOptions(&flags);
    if (FAILED(hr))
        return hr;
    hr = dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    if (FAILED(hr))
        return hr;
    const COMDLG_FILTERSPEC filter{L"FBX files", L"*.fbx"};
    hr = dialog->SetFileTypes(1, &filter);
    if (FAILED(hr))
        return hr;
    hr = dialog->Show(window);
    if (FAILED(hr))
        return hr;
    ComPtr<IShellItem> item;
    hr = dialog->GetResult(item.GetAddressOf());
    if (FAILED(hr))
        return hr;
    PWSTR filename = nullptr;
    hr = item->GetDisplayName(SIGDN_FILESYSPATH, &filename);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(filename, &CoTaskMemFree);
    if (SUCCEEDED(hr))
        path = owned.get();
    return hr;
}

class PreviewApp : public Application, public KeyEventListener
{
public:
    PreviewApp(std::filesystem::path input, bool interactive, PreviewStyle style, PreviewShaders shaders,
        RendererType /*renderer*/, std::optional<Scene> initialScene)
        : Application("FBXViewer"),
          interactive_(interactive),
          initialStyle_(style),
          initialShaders_(std::move(shaders)),
          initialScene_(std::move(initialScene)),
          initialPath_(std::move(input))
    {
    }

    bool ShaderDrawFailed() const { return controller_.ShaderDrawFailed(); }

    bool OnInitApp() override
    {
        ResolveWindowsShaderPaths(initialShaders_);
        std::string initError;
        if (!controller_.Initialize(interactive_, initialStyle_, std::move(initialShaders_),
                std::move(initialScene_), std::move(initialPath_), initError))
            return false;

        if (!interactive_)
            return true;

        window_ = GetHWNDFromScreen(CPlatform::MainScreen);
        if (!EnableGui(CPlatform::MainScreen))
            return false;
        ImGui::GetIO().IniFilename = nullptr;
        DragAcceptFiles(window_, TRUE);
        GEventDisPatcher->AddKeyEventListener(this);
        return true;
    }

    bool HandleWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        const auto scanCode = (lParam >> 16) & 0xff;
        const bool consoleKey = scanCode == 0x29 || (scanCode == 0 && wParam == VK_OEM_3);
        if (window_ && consoleKey && (message == WM_KEYDOWN || message == WM_KEYUP))
        {
            if (message == WM_KEYDOWN && !(lParam & (1L << 30)))
            {
                controller_.Console().Toggle();
                EndDrag();
            }
            return true;
        }
        if (window_ && (message == WM_CHAR || message == WM_DEADCHAR) &&
            (scanCode == 0x29 || (scanCode == 0 && (wParam == 0x60 || wParam == '~'))))
            return true;

        if (controller_.Console().IsOpen() && ((message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
            (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST)))
            return false;

        switch (message)
        {
        case WM_KEYDOWN:
            if (wParam == 'O' && (GetKeyState(VK_CONTROL) & 0x8000))
            {
                if (!(lParam & (1L << 30)))
                    openDialog_ = true;
                return true;
            }
            break;
        case WM_DROPFILES:
        {
            struct Drop
            {
                HDROP handle;
                ~Drop() { DragFinish(handle); }
            } drop{reinterpret_cast<HDROP>(wParam)};
            if (DragQueryFileW(drop.handle, 0xffffffff, nullptr, 0) != 1)
            {
                controller_.UiState().error = "Drop one file at a time.";
                return true;
            }
            const auto length = DragQueryFileW(drop.handle, 0, nullptr, 0);
            std::wstring file(static_cast<std::size_t>(length) + 1, L'\0');
            const auto copied = DragQueryFileW(drop.handle, 0, file.data(), length + 1);
            if (!copied)
            {
                controller_.UiState().error = "Could not read the dropped path.";
                return true;
            }
            file.resize(copied);
            controller_.QueueOpenModel(std::filesystem::path(std::move(file)));
            return true;
        }
        case WM_KILLFOCUS:
            consoleKeys_.reset();
            if (controller_.Console().IsOpen())
            {
                auto& io = ImGui::GetIO();
                std::fill_n(io.KeysDown, IM_ARRAYSIZE(io.KeysDown), false);
                std::fill_n(io.MouseDown, IM_ARRAYSIZE(io.MouseDown), false);
            }
            [[fallthrough]];
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
            EndDrag();
            break;
        }
        return HandleViewportInput(window, message, wParam, lParam);
    }

    bool CaptureConsoleInput(UINT message, WPARAM key)
    {
        if (key < consoleKeys_.size())
        {
            if (message == WM_KEYDOWN && controller_.Console().IsOpen())
                consoleKeys_.set(key);
            if (message == WM_KEYUP && consoleKeys_.test(key))
            {
                consoleKeys_.reset(key);
                return true;
            }
        }
        return controller_.Console().IsOpen();
    }

    void OnUpdate(float seconds) override
    {
        if (std::exchange(openDialog_, false))
        {
            std::filesystem::path selected;
            const auto result = PickFbxFile(window_, selected);
            if (SUCCEEDED(result))
                controller_.QueueOpenModel(std::move(selected));
            else if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
                controller_.UiState().error = "Could not open the Windows file dialog.";
        }

        controller_.Update(seconds);
    }

    void OnRender() override
    {
        uint width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        const float dpiScale = window_
            ? static_cast<float>(GetWindowDpi(window_)) / USER_DEFAULT_SCREEN_DPI
            : 1.0f;
        const auto actions = controller_.Render(width, height, dpiScale);
        if (actions.openDialog)
            openDialog_ = true;
        if (actions.endDrag || controller_.UiState().uvView || controller_.Viewport().Empty())
            EndDrag();
    }

    bool HandleViewportInput(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        POINT position{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        switch (message)
        {
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        {
            if (drag_)
                return true;
            const float fx = static_cast<float>(position.x);
            const float fy = static_cast<float>(position.y);
            if (controller_.PointOverUiOverlay(fx, fy) ||
                (ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse))
                return false;
            viewportFocused_ = controller_.PointInViewport(fx, fy);
            if (!viewportFocused_ || !controller_.CanStartViewportInput())
                return false;
            const auto mode = message == WM_RBUTTONDOWN ? PreviewDrag::Camera :
                message == WM_MBUTTONDOWN ? PreviewDrag::Pan :
                wParam & MK_CONTROL ? PreviewDrag::Light : PreviewDrag::Model;
            const WPARAM button = message == WM_RBUTTONDOWN ? MK_RBUTTON :
                message == WM_MBUTTONDOWN ? MK_MBUTTON : MK_LBUTTON;
            SetCapture(window);
            if (GetCapture() != window)
                return false;
            drag_ = ViewportDrag{mode, button, position};
            return true;
        }
        case WM_MOUSEMOVE:
            if (!drag_)
                return false;
            if (!(wParam & drag_->button))
            {
                EndDrag();
                return true;
            }
            controller_.ApplyDrag(drag_->mode,
                static_cast<float>(position.x - drag_->last.x),
                static_cast<float>(position.y - drag_->last.y),
                controller_.Ui().DpiScale());
            drag_->last = position;
            return true;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
            if (!drag_)
                return false;
            if ((message == WM_LBUTTONUP && drag_->button == MK_LBUTTON) ||
                (message == WM_RBUTTONUP && drag_->button == MK_RBUTTON) ||
                (message == WM_MBUTTONUP && drag_->button == MK_MBUTTON))
                EndDrag();
            return true;
        case WM_MOUSEWHEEL:
            if (drag_)
                return true;
            if (!controller_.CanStartViewportInput() || !ScreenToClient(window, &position))
                return false;
            if (controller_.PointOverUiOverlay(static_cast<float>(position.x), static_cast<float>(position.y)) ||
                (ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse) ||
                !controller_.PointInViewport(static_cast<float>(position.x), static_cast<float>(position.y)))
                return false;
            controller_.Zoom(static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA);
            return true;
        }
        return false;
    }

    void OnKeyEvent(const KeyEvent& event) override
    {
        if (event.Type != KeyEvent::KeyUp || !viewportFocused_ || !controller_.Session().Model())
            return;
        if (controller_.UiState().uvView)
        {
            if (event.Code == KeyEvent::KEYCODE_F)
                controller_.UiState().fitUv = true;
            return;
        }
        if ((GetKeyState(VK_CONTROL) | GetKeyState(VK_MENU)) & 0x8000)
            return;
        if (event.Code == KeyEvent::KEYCODE_TAB)
        {
            controller_.ToggleWireframe();
            return;
        }
        constexpr std::pair<unsigned, PreviewAxis> axes[] = {
            {'F', PreviewAxis::Front}, {'B', PreviewAxis::Back}, {'T', PreviewAxis::Top},
            {'D', PreviewAxis::Bottom}, {'L', PreviewAxis::Left}, {'R', PreviewAxis::Right}
        };
        for (const auto& [key, axis] : axes)
        {
            if (event.Code == key)
            {
                EndDrag();
                controller_.AlignView(axis);
                return;
            }
        }
        if (event.Code == KeyEvent::KEYCODE_HOME)
        {
            EndDrag();
            controller_.FitView();
        }
    }

    void OnShutdownApp() override
    {
        EndDrag();
        if (window_)
            DragAcceptFiles(window_, FALSE);
        GEventDisPatcher->RemoveKeyEventListener(this);
        controller_.Shutdown();
    }

    struct AgentBindingGuard
    {
        ScopedInspectNode inspect;
        ScopedCheckpointProvider checkpoint;
    };

    AgentBindingGuard RegisterAgentCommands(AgentServer& server)
    {
        auto buildStateJson = [this]() -> json {
            static constexpr std::array<const char*, 4> SurfaceNames{"material", "solid", "checker", "vertex-color"};
            static constexpr std::array<const char*, 3> WireframeNames{"off", "overlay", "only"};
            const auto* model = controller_.Session().Model();
            const auto& style = controller_.Style();
            const auto& settings = controller_.Settings();
            json state{
                {"has_model", model != nullptr},
                {"model_path", model ? json(model->path.u8string()) : json(nullptr)},
                {"wireframe", WireframeNames[static_cast<std::size_t>(style.wireframe)]},
                {"surface", SurfaceNames[static_cast<std::size_t>(style.surface)]},
                {"exposure_ev", settings.exposureEv},
                {"show_sky", settings.showSky},
                {"fxaa", settings.fxaa},
                {"bloom", settings.bloom.enabled},
                {"viewport_focused", viewportFocused_},
            };
            if (model)
            {
                state["triangle_count"] = model->scene.indices.size() / 3;
                state["vertex_count"] = model->scene.vertices.size();
                state["node_count"] = model->scene.nodes.size();
                state["material_count"] = model->scene.materials.size();
            }
            return state;
        };

        server.RegisterCommand(
            AgentCommandSpec{
                "fbxviewer.get_state",
                "app",
                "Get current FBXViewer model path and display style.",
                json{{"type", "object"}, {"properties", json::object()}},
                AgentPermission::ReadOnly,
                false,
            },
            [buildStateJson](const json&, const AgentRequestContext&) -> AgentResponse {
                return AgentResponse::Ok(buildStateJson());
            });
        server.RegisterAlias("get_state", "fbxviewer.get_state");

        server.RegisterCommand(
            AgentCommandSpec{
                "fbxviewer.open_model",
                "app",
                "Open an FBX model file in the running viewer.",
                json{{"type", "object"}, {"required", json::array({"path"})}, {"properties", json{
                    {"path", json{{"type", "string"}}},
                }}},
                AgentPermission::ProcessControl,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                const auto pathIt = params.find("path");
                if (pathIt == params.end() || !pathIt->is_string())
                    return AgentResponse::Fail("invalid_path", "Expected a model path string.");
                const auto& utf8 = pathIt->get_ref<const std::string&>();
                if (utf8.empty() || utf8.find('\0') != std::string::npos)
                    return AgentResponse::Fail("invalid_path", "Expected a nonempty model path.");
                std::error_code pathError;
                const auto absolute = std::filesystem::absolute(std::filesystem::u8path(utf8), pathError);
                if (pathError)
                    return AgentResponse::Fail("invalid_path", pathError.message());
                if (!controller_.OpenModelNow(absolute))
                    return AgentResponse::Fail("model_load_failed", controller_.UiState().error);
                EndDrag();
                viewportFocused_ = true;
                server.BumpRevision("fbxviewer.open_model");
                return AgentResponse::Ok(buildStateJson());
            });
        server.RegisterAlias("open_model", "fbxviewer.open_model");

        server.RegisterCommand(
            AgentCommandSpec{
                "fbxviewer.set_wireframe",
                "app",
                "Set wireframe display mode to off, overlay, or only.",
                json{{"type", "object"}, {"required", json::array({"mode"})}, {"properties", json{
                    {"mode", json{{"type", "string"}, {"enum", json::array({"off", "overlay", "only"})}}},
                }}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                const auto modeIt = params.find("mode");
                if (modeIt == params.end() || !modeIt->is_string())
                    return AgentResponse::Fail("invalid_mode", "Expected mode off, overlay or only.");
                const auto& requested = modeIt->get_ref<const std::string&>();
                if (requested == "off")
                    controller_.SetWireframe(WireframeMode::Off);
                else if (requested == "overlay")
                    controller_.SetWireframe(WireframeMode::Overlay);
                else if (requested == "only")
                    controller_.SetWireframe(WireframeMode::Only);
                else
                    return AgentResponse::Fail("invalid_mode", "Expected mode off, overlay or only.");
                server.BumpRevision("fbxviewer.set_wireframe");
                return AgentResponse::Ok(buildStateJson());
            });
        server.RegisterAlias("set_wireframe", "fbxviewer.set_wireframe");

        server.RegisterCommand(
            AgentCommandSpec{
                "fbxviewer.set_surface",
                "app",
                "Set surface display mode to material, solid, checker, or vertex-color.",
                json{{"type", "object"}, {"required", json::array({"mode"})}, {"properties", json{
                    {"mode", json{{"type", "string"}, {"enum", json::array({"material", "solid", "checker", "vertex-color"})}}},
                }}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                const auto modeIt = params.find("mode");
                if (modeIt == params.end() || !modeIt->is_string())
                    return AgentResponse::Fail("invalid_mode", "Expected material, solid, checker, or vertex-color.");
                const auto& requested = modeIt->get_ref<const std::string&>();
                if (requested == "material")
                    controller_.SetSurface(SurfaceMode::Material);
                else if (requested == "solid")
                    controller_.SetSurface(SurfaceMode::Solid);
                else if (requested == "checker")
                    controller_.SetSurface(SurfaceMode::Checker);
                else if (requested == "vertex-color")
                    controller_.SetSurface(SurfaceMode::VertexColor);
                else
                    return AgentResponse::Fail("invalid_mode", "Expected material, solid, checker, or vertex-color.");
                server.BumpRevision("fbxviewer.set_surface");
                return AgentResponse::Ok(buildStateJson());
            });

        server.RegisterCommand(
            AgentCommandSpec{
                "fbxviewer.align_view",
                "app",
                "Align the viewport camera to front, back, top, bottom, left, or right.",
                json{{"type", "object"}, {"required", json::array({"axis"})}, {"properties", json{
                    {"axis", json{{"type", "string"}, {"enum", json::array({"front", "back", "top", "bottom", "left", "right"})}}},
                }}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                const auto axisIt = params.find("axis");
                if (axisIt == params.end() || !axisIt->is_string())
                    return AgentResponse::Fail("invalid_params", "Expected axis string.");
                const auto& axis = axisIt->get_ref<const std::string&>();
                PreviewAxis target = PreviewAxis::Front;
                if (axis == "front") target = PreviewAxis::Front;
                else if (axis == "back") target = PreviewAxis::Back;
                else if (axis == "top") target = PreviewAxis::Top;
                else if (axis == "bottom") target = PreviewAxis::Bottom;
                else if (axis == "left") target = PreviewAxis::Left;
                else if (axis == "right") target = PreviewAxis::Right;
                else return AgentResponse::Fail("invalid_params", "Expected front, back, top, bottom, left, or right.");
                EndDrag();
                controller_.AlignView(target);
                server.BumpRevision("fbxviewer.align_view");
                return AgentResponse::Ok(buildStateJson());
            });

        server.RegisterCommand(
            AgentCommandSpec{
                "fbxviewer.fit_view",
                "app",
                "Refit the viewport camera to the currently loaded model.",
                json{{"type", "object"}, {"properties", json::object()}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json&, const AgentRequestContext&) -> AgentResponse {
                EndDrag();
                controller_.FitView();
                server.BumpRevision("fbxviewer.fit_view");
                return AgentResponse::Ok(buildStateJson());
            });

        AgentBindingGuard guard;
        guard.inspect = ScopedInspectNode(InspectHub::Get(), "fbxviewer",
            "FBXViewer loaded model stats and display settings.",
            [buildStateJson](AgentDetailLevel) -> json { return buildStateJson(); });
        guard.checkpoint = ScopedCheckpointProvider(CheckpointRegistry::Get(), "fbxviewer",
            CheckpointProvider{
                [this]() -> json {
                    const auto& style = controller_.Style();
                    const auto& settings = controller_.Settings();
                    return json{
                        {"wireframe", static_cast<int>(style.wireframe)},
                        {"surface", static_cast<int>(style.surface)},
                        {"exposure_ev", settings.exposureEv},
                        {"show_sky", settings.showSky},
                        {"fxaa", settings.fxaa},
                        {"bloom", settings.bloom.enabled},
                    };
                },
                [this](const json& data, std::string& error) -> bool {
                    if (!data.is_object())
                    {
                        error = "Expected object for fbxviewer checkpoint.";
                        return false;
                    }
                    const int wf = data.value("wireframe", static_cast<int>(controller_.Style().wireframe));
                    const int sf = data.value("surface", static_cast<int>(controller_.Style().surface));
                    if (wf >= 0 && wf <= 2)
                        controller_.SetWireframe(static_cast<WireframeMode>(wf));
                    if (sf >= 0 && sf <= 3)
                        controller_.SetSurface(static_cast<SurfaceMode>(sf));
                    auto& settings = controller_.Settings();
                    settings.exposureEv = data.value("exposure_ev", settings.exposureEv);
                    settings.showSky = data.value("show_sky", settings.showSky);
                    settings.fxaa = data.value("fxaa", settings.fxaa);
                    settings.bloom.enabled = data.value("bloom", settings.bloom.enabled);
                    EndDrag();
                    return true;
                },
            });
        return guard;
    }

    NamedPipeResponse HandlePipeRequest(std::string_view command, const json& params)
    {
        const PreviewIpcHooks hooks{
            [this](const std::filesystem::path& path, std::string& error)
            {
                if (controller_.OpenModelNow(path))
                {
                    EndDrag();
                    viewportFocused_ = true;
                    return true;
                }
                error = controller_.UiState().error;
                return false;
            },
            [this](WireframeMode mode) { controller_.SetWireframe(mode); },
            [this]() -> std::optional<std::filesystem::path>
            {
                const auto* model = controller_.Session().Model();
                return model ? std::optional<std::filesystem::path>(model->path) : std::nullopt;
            },
            [this]() { return controller_.Style().wireframe; },
        };
        return HandlePreviewIpcCommand(command, params, hooks);
    }

private:
    struct ViewportDrag
    {
        PreviewDrag mode;
        WPARAM button;
        POINT last;
    };

    void EndDrag()
    {
        if (!drag_)
            return;
        drag_.reset();
        if (GetCapture() == window_)
            ReleaseCapture();
    }

    const bool interactive_;
    PreviewStyle initialStyle_;
    PreviewShaders initialShaders_;
    std::optional<Scene> initialScene_;
    std::filesystem::path initialPath_;
    bool openDialog_ = false;
    std::optional<ViewportDrag> drag_;
    bool viewportFocused_ = true;
    HWND window_ = nullptr;
    PreviewController controller_;
    std::bitset<256> consoleKeys_;
};

} // namespace

int RunPreview(const std::filesystem::path& input, PreviewShaders shaders, RendererType renderer,
    std::optional<Scene> scene, std::wstring_view pipeName, bool headless, bool agentReadOnly,
    const std::filesystem::path& startupProfile, bool exitAfterFirstFrame)
{
    PreviewApp app(input, true, {}, std::move(shaders), renderer, std::move(scene));
    WindowsApplicationOptions options;
    options.title = renderer == RendererType::Vulkan ? L"FBXViewer [Vulkan]" : L"FBXViewer";
    options.rendererOverride = renderer;
    options.perMonitorDpi = true;
    options.headless = headless;
    options.startupProfileOutput = startupProfile;
    options.exitAfterFirstFrame = exitAfterFirstFrame;
    AgentServer agentServer;
    AgentPipeOptions agentPipe;
    PreviewApp::AgentBindingGuard agentBinding;
    if (!pipeName.empty())
    {
        agentServer.SetMode(agentReadOnly ? AgentMode::ReadOnly : AgentMode::Dev);
        agentBinding = app.RegisterAgentCommands(agentServer);
        agentPipe.name = pipeName;
        agentPipe.server = &agentServer;
        options.agentPipe = &agentPipe;
    }
    options.handleMessage = [&](HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        return app.HandleWindowMessage(window, message, wParam, lParam);
    };
    options.captureInput = [&](UINT message, WPARAM key) { return app.CaptureConsoleInput(message, key); };
    if (RunWindowsApplication("", options) == 0)
        return 0;
    std::cerr << "error: preview startup or rendering failed. See GaEngine.log for diagnostics.\n";
    return 4;
}

int RenderPreview(const std::filesystem::path& input, Scene scene, PreviewStyle style,
    PreviewShaders shaders, RendererType renderer, const std::filesystem::path& output,
    const std::filesystem::path& startupProfile)
{
    const auto* backend = renderer == RendererType::Vulkan ? "Vulkan" : "DX11";
    PreviewApp app(input, false, style, std::move(shaders), renderer, std::move(scene));
    WindowsApplicationOptions options;
    options.title = L"FBXViewer";
    options.rendererOverride = renderer;
    options.startupProfileOutput = startupProfile;
    constexpr int renderFailure = 4;
    constexpr int outputFailure = 5;
    int failure = renderFailure;
    options.width = 1280;
    options.height = 720;
    options.captureFrame = [&]()
    {
        if (app.ShaderDrawFailed())
            return false;
        FramePixels frame;
        if (!ReadRenderFrame(frame))
        {
            std::cerr << "error: " << backend << " frame readback failed\n";
            return false;
        }
        std::string pngError;
        if (!SavePreviewPng(frame, output, pngError))
        {
            failure = outputFailure;
            std::cerr << "error: PNG output failed (" << pngError << ")\n";
            return false;
        }
        return true;
    };

    if (RunWindowsApplication("", options) == 0)
        return 0;
    if (failure == renderFailure)
        std::cerr << "error: " << backend << " preview failed. See GaEngine.log for backend diagnostics.\n";
    return failure;
}

} // namespace FbxViewer
