#include "FbxPreview.h"
#include "FbxPreviewIpc.h"
#include "FbxPreviewRenderer.h"
#include "FbxPreviewSession.h"
#include "FbxPreviewUi.h"
#include "NamedPipe.h"

#include "Core/Application.h"
#include "Core/CmdSystem.h"
#include "PlatformWin.h"
#include "Render/ConsoleOverlay.h"
#include "Render/FrameReadback.h"
#include "Render/Gui.h"
#include "Render/Renderer.h"
#include "Scene/Camera.h"
#include "Scene/Input.h"
#include "imgui.h"
#include "imgui/imgui_internal.h"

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
        RendererType renderer, std::optional<Scene> initialScene)
        : Application("FBXViewer"), pendingPath_(std::move(input)), initialScene_(std::move(initialScene)),
          interactive_(interactive), style_(style), session_(renderer != RendererType::Vulkan), settings_(std::move(shaders))
    {
        settings_.fxaa = PreviewFxaaEnabledAtStartup();
    }

    bool ShaderDrawFailed() const { return renderer_.ShaderDrawFailed(); }

    bool OnInitApp() override
    {
        shadowsEnabled_ = IRenderDevice::GetActiveType() != RendererType::Vulkan && settings_.ShadowsEnabled(interactive_);
        if (!renderer_.Initialize(settings_, style_, interactive_, session_.VertexFactory(), uiState_.error))
            return false;
        for (const auto& preset : settings_.texturePresets)
        {
            if (!session_.LoadRoutePreset(preset, uiState_.error))
            {
                std::cerr << "error: " << uiState_.error << '\n';
                return false;
            }
        }
        if (!interactive_ && !settings_.texturePresets.empty() &&
            (style_.surface != SurfaceMode::Material || !renderer_.SupportsRoutedTextures()))
        {
            std::cerr << "error: --texture-preset requires --mode material and the routed PBR Shader\n";
            return false;
        }

        if (initialScene_)
        {
            if (!session_.ReplaceModel(pendingPath_, std::move(*initialScene_), uiState_.error))
            {
                std::cerr << "error: " << uiState_.error << '\n';
                return false;
            }
            initialScene_.reset();
            pendingPath_.clear();
        }
        if (!interactive_)
            return true;

        window_ = GetHWNDFromScreen(CPlatform::MainScreen);
        if (!EnableGui(CPlatform::MainScreen))
            return false;
        ImGui::GetIO().IniFilename = nullptr;
        DragAcceptFiles(window_, TRUE);
        GEventDisPatcher->AddKeyEventListener(this);
        modelCommand_.emplace(GetCommandSystem().RegisterCommand("fbxviewer.model",
            "fbxviewer.model - Show the loaded model path and node count.",
            [this](const Arguments& args) -> CommandResult {
                if (args.NumArgs() != 1)
                    return {false, {"Usage: fbxviewer.model"}};
                const auto* model = session_.Model();
                if (!model)
                    return {true, {"No FBX model loaded."}};
                return {true, {model->path.u8string(), "Nodes: " + std::to_string(model->scene.nodes.size())}};
            }));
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
                console_.Toggle();
                EndDrag();
            }
            return true;
        }
        if (window_ && (message == WM_CHAR || message == WM_DEADCHAR) &&
            (scanCode == 0x29 || (scanCode == 0 && (wParam == 0x60 || wParam == '~'))))
            return true;

        // Let the ImGui backend see the input, then stop it before the engine dispatcher.
        if (console_.IsOpen() && ((message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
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
                uiState_.error = "Drop one file at a time.";
                return true;
            }
            const auto length = DragQueryFileW(drop.handle, 0, nullptr, 0);
            std::wstring file(static_cast<std::size_t>(length) + 1, L'\0');
            const auto copied = DragQueryFileW(drop.handle, 0, file.data(), length + 1);
            if (!copied)
            {
                uiState_.error = "Could not read the dropped path.";
                return true;
            }
            file.resize(copied);
            std::filesystem::path path(std::move(file));
            const auto extension = LowerExtension(path);
            if (extension == ".fbx")
            {
                pendingPath_ = std::move(path);
                return true;
            }
            if (extension == ".json")
            {
                pendingRoute_ = std::move(path);
                return true;
            }
            POINT point{};
            const auto target = DragQueryPoint(drop.handle, &point) != FALSE
                ? ui_.HitTestTextureTarget(uiState_, point) : std::nullopt;
            if (target)
                pendingTexture_ = TextureDrop{target->node, target->slot, target->map, std::move(path)};
            else if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".tga")
                uiState_.error = "Drop the texture onto a target under Material slots.";
            else
                pendingPath_ = std::move(path);
            return true;
        }
        case WM_KILLFOCUS:
            consoleKeys_.reset();
            if (console_.IsOpen())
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
            if (message == WM_KEYDOWN && console_.IsOpen())
                consoleKeys_.set(key);
            if (message == WM_KEYUP && consoleKeys_.test(key))
            {
                consoleKeys_.reset(key);
                return true;
            }
        }
        return console_.IsOpen();
    }

    void OnUpdate(float seconds) override
    {
        if (std::exchange(openDialog_, false))
        {
            std::filesystem::path selected;
            const auto result = PickFbxFile(window_, selected);
            if (SUCCEEDED(result))
                pendingPath_ = std::move(selected);
            else if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
                uiState_.error = "Could not open the Windows file dialog.";
        }

        if (!pendingPath_.empty())
            OpenModel(std::exchange(pendingPath_, {}));
        if (!pendingRoute_.empty())
            session_.LoadRoutePreset(std::exchange(pendingRoute_, {}), uiState_.error);
        if (pendingTexture_)
        {
            const auto drop = std::exchange(pendingTexture_, std::nullopt);
            uiState_.textureErrorNode = drop->node;
            uiState_.textureErrorSlot = drop->slot;
            if (session_.SetMaterialTexture(drop->node, drop->slot, drop->map, drop->path, uiState_.textureError))
                uiState_.error.clear();
            else
                uiState_.textureError = drop->path.filename().u8string() + ": " + uiState_.textureError;
        }
        session_.UpdateAnimation(uiState_.scrubbingAnimation ? 0.0 : seconds);
        session_.UpdateTextureRoutes();
    }

    void OnRender() override
    {
        uint width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        int sidebar = 0;
        uint viewHeight = height;
        float consoleHeight = 0.0f;
        if (interactive_)
        {
            const auto actions = ui_.DrawFrame(window_, width, height, session_, style_, settings_, renderer_,
                shadowsEnabled_, uiState_, sidebar, viewHeight);
            consoleHeight = console_.Draw();
            if (actions.openDialog)
                openDialog_ = true;
            if (actions.endDrag)
                EndDrag();
            if (actions.wireframe)
                SetWireframe(*actions.wireframe);
            if (actions.materialPreset)
                renderer_.SelectMaterialPreset(*actions.materialPreset, session_.VertexFactory(), uiState_.error);
        }

        viewport_ = {sidebar, 0, static_cast<LONG>(width), static_cast<LONG>(viewHeight)};
        const Color clearColor(0.07f, 0.09f, 0.12f, 1.0f);
        GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, clearColor);
        const auto* model = session_.Model();
        if (uiState_.uvView || IsRectEmpty(&viewport_))
        {
            EndDrag();
            return;
        }

        if (model && style_.surface == SurfaceMode::Checker && style_.wireframe != WireframeMode::Only)
        {
            const auto node = SelectedNodeIndex(*model);
            const auto set = node ? ChosenUvIndex(uiState_, model->scene.nodes[*node]) : 0;
            if (!session_.SetCheckerUv(node, set, uiState_.checkerError))
                style_.surface = SurfaceMode::Solid;
        }

        const auto selectedNode = model ? SelectedNodeIndex(*model) : std::nullopt;
        const std::size_t selectedUv = (model && selectedNode)
            ? ChosenUvIndex(uiState_, model->scene.nodes[*selectedNode]) : 0;
        const bool fitSkeleton = std::exchange(uiState_.fitSkeleton, false);

        const PreviewRenderRequest request{
            sidebar,
            width,
            height,
            viewHeight,
            clearColor,
            style_,
            settings_,
            interactive_,
            shadowsEnabled_,
            uiState_.normalMapsEnabled,
            uiState_.showSkeleton,
            fitSkeleton,
            uiState_.showNormals,
            uiState_.showTangentSpace,
            selectedNode,
            selectedUv,
        };
        const auto result = renderer_.RenderFrame(session_, camera_, request, uiState_.error);
        if (interactive_ && model && result.rendered)
        {
            const GizmoViewport viewport{static_cast<float>(sidebar), 0,
                static_cast<float>(width - sidebar), static_cast<float>(viewHeight), ui_.DpiScale()};
            const bool showSkeleton = uiState_.showSkeleton && !model->skeleton.empty();
            ui_.DrawViewportOverlays(*model, session_, result.drawView, result.view,
                Vector3f(settings_.lightDirection.data()), viewport, showSkeleton, consoleHeight);
        }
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
            viewportFocused_ = PtInRect(&viewport_, position) != FALSE;
            if (!viewportFocused_ || !CanStartViewportInput())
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
            ApplyPreviewDrag(drag_->mode, float(position.x - drag_->last.x), float(position.y - drag_->last.y),
                ui_.CurrentDpi() ? ui_.DpiScale() : 1.0f, camera_.GetFov(), float(viewport_.right - viewport_.left),
                float(viewport_.bottom - viewport_.top), session_.orbit, session_.modelRotation, settings_.lightDirection);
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
            if (!CanStartViewportInput() || !ScreenToClient(window, &position) || !PtInRect(&viewport_, position))
                return false;
            session_.orbit.ZoomBy(float(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA);
            return true;
        }
        return false;
    }

    void OnKeyEvent(const KeyEvent& event) override
    {
        if (event.Type != KeyEvent::KeyUp || !viewportFocused_ || !session_.Model())
            return;
        if (uiState_.uvView)
        {
            if (event.Code == KeyEvent::KEYCODE_F)
                uiState_.fitUv = true;
            return;
        }
        if ((GetKeyState(VK_CONTROL) | GetKeyState(VK_MENU)) & 0x8000)
            return;
        if (event.Code == KeyEvent::KEYCODE_TAB)
        {
            SetWireframe(style_.wireframe == WireframeMode::Only ? previousWireframe_ : WireframeMode::Only);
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
                session_.AlignView(axis);
                uiState_.fitSkeleton = uiState_.showSkeleton;
                return;
            }
        }
        if (event.Code == KeyEvent::KEYCODE_HOME)
        {
            EndDrag();
            session_.orbit.Fit();
            uiState_.fitSkeleton = uiState_.showSkeleton;
        }
    }

    void OnShutdownApp() override
    {
        modelCommand_.reset();
        EndDrag();
        if (window_)
            DragAcceptFiles(window_, FALSE);
        GEventDisPatcher->RemoveKeyEventListener(this);
        session_.Clear();
        renderer_.Shutdown();
    }

    NamedPipeResponse HandlePipeRequest(std::string_view command, const json& params)
    {
        const PreviewIpcHooks hooks{
            [this](const std::filesystem::path& path, std::string& error)
            {
                if (OpenModel(path))
                    return true;
                error = uiState_.error;
                return false;
            },
            [this](WireframeMode mode) { SetWireframe(mode); },
            [this]() -> std::optional<std::filesystem::path>
            {
                const auto* model = session_.Model();
                return model ? std::optional<std::filesystem::path>(model->path) : std::nullopt;
            },
            [this]() { return style_.wireframe; },
        };
        return HandlePreviewIpcCommand(command, params, hooks);
    }

private:
    struct TextureDrop
    {
        std::size_t node;
        std::size_t slot;
        MaterialMap map;
        std::filesystem::path path;
    };

    struct ViewportDrag
    {
        PreviewDrag mode;
        WPARAM button;
        POINT last;
    };

    bool OpenModel(const std::filesystem::path& path)
    {
        pendingTexture_.reset();
        if (!session_.OpenModel(path, uiState_.error))
        {
            uiState_.error = path.filename().u8string() + ": " + uiState_.error;
            return false;
        }

        EndDrag();
        viewportFocused_ = true;
        uiState_.resetTreeScroll = true;
        style_ = {};
        previousWireframe_ = WireframeMode::Off;
        uiState_.uvView = false;
        uiState_.uvChoices.clear();
        uiState_.fitUv = true;
        uiState_.fitSkeleton = uiState_.showSkeleton;
        uiState_.checkerError.clear();
        uiState_.textureError.clear();
        renderer_.ResetModelState();
        return true;
    }

    bool CanStartViewportInput() const
    {
        const auto* gui = ImGui::GetCurrentContext();
        return !uiState_.uvView && session_.Model() && gui && !ImGui::IsAnyItemActive() &&
            gui->OpenPopupStack.empty();
    }

    void EndDrag()
    {
        if (!drag_)
            return;
        drag_.reset();
        if (GetCapture() == window_)
            ReleaseCapture();
    }

    void SetWireframe(WireframeMode mode)
    {
        if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
            return;
        if (mode != WireframeMode::Only)
            previousWireframe_ = mode;
        style_.wireframe = mode;
    }

    std::optional<std::size_t> SelectedNodeIndex(const PreviewModel& model) const
    {
        if (session_.selectedNode)
            return model.nodeIndices.at(*session_.selectedNode);
        return {};
    }

    std::filesystem::path pendingPath_;
    std::optional<Scene> initialScene_;
    const bool interactive_;
    PreviewStyle style_;
    WireframeMode previousWireframe_ = WireframeMode::Off;
    RECT viewport_{};
    bool openDialog_ = false;
    std::optional<ViewportDrag> drag_;
    bool viewportFocused_ = true;
    std::optional<TextureDrop> pendingTexture_;
    std::filesystem::path pendingRoute_;
    HWND window_ = nullptr;
    PreviewSession session_;
    PreviewRenderer renderer_;
    PreviewUi ui_;
    PreviewUiState uiState_;
    Camera camera_;
    PreviewShaders settings_;
    bool shadowsEnabled_ = false;
    ConsoleOverlay console_;
    std::bitset<256> consoleKeys_;
    std::optional<ConsoleCommand> modelCommand_;
};

} // namespace

int RunPreview(const std::filesystem::path& input, PreviewShaders shaders, RendererType renderer,
    std::optional<Scene> scene, std::wstring_view pipeName)
{
    PreviewApp app(input, true, {}, std::move(shaders), renderer, std::move(scene));
    WindowsApplicationOptions options;
    options.title = renderer == RendererType::Vulkan ? L"FBXViewer [Vulkan]" : L"FBXViewer";
    options.rendererOverride = renderer;
    options.perMonitorDpi = true;
    NamedPipeOptions pipe;
    if (!pipeName.empty())
    {
        pipe.name = pipeName;
        pipe.handleRequest = [&](std::string_view command, const json& params)
        {
            return app.HandlePipeRequest(command, params);
        };
        options.namedPipe = &pipe;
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
    PreviewShaders shaders, RendererType renderer, const std::filesystem::path& output)
{
    const auto* backend = renderer == RendererType::Vulkan ? "Vulkan" : "DX11";
    PreviewApp app(input, false, style, std::move(shaders), renderer, std::move(scene));
    WindowsApplicationOptions options;
    options.title = L"FBXViewer";
    options.rendererOverride = renderer;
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
        const HRESULT hr = SavePreviewPng(frame, output);
        if (FAILED(hr))
        {
            failure = outputFailure;
            std::cerr << "error: PNG output failed (0x" << std::hex << static_cast<unsigned long>(hr) << ")\n";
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
