#include "AndroidFbxViewerApp.h"

#include "AndroidFileSystem.h"
#include "Core/Log.h"
#include "GuiAndroid.h"
#include "Render/Gui.h"
#include "Render/Renderer.h"
#include "System/Platform.h"
#include "imgui.h"
#include "imgui/imgui_internal.h"
#include "tinygltf/json.hpp"

#include <algorithm>
#include <android/asset_manager.h>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <fstream>
#include <optional>
#include <string_view>
#include <vector>

namespace FbxViewer
{
namespace
{

using namespace Aurora;

bool SyncAssetToFile(AAssetManager* mgr, const char* assetRelPath, const std::filesystem::path& destPath)
{
    std::error_code ec;
    if (std::filesystem::is_regular_file(destPath, ec) && std::filesystem::file_size(destPath, ec) > 0)
    {
        return true;
    }

    if (mgr == nullptr)
    {
        return false;
    }

    AAsset* asset = AAssetManager_open(mgr, assetRelPath, AASSET_MODE_STREAMING);
    if (asset == nullptr)
    {
        if (GLog)
            GLog->Warning("AndroidFbxViewerApp: missing APK asset '%s'", assetRelPath);
        return false;
    }

    const off64_t len = AAsset_getLength64(asset);
    if (len <= 0)
    {
        AAsset_close(asset);
        return false;
    }

    std::filesystem::create_directories(destPath.parent_path(), ec);
    std::ofstream out(destPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        AAsset_close(asset);
        if (GLog)
            GLog->Error("AndroidFbxViewerApp: cannot write '%s'", destPath.u8string().c_str());
        return false;
    }

    std::vector<char> buffer(64 * 1024);
    int rd = 0;
    while ((rd = AAsset_read(asset, buffer.data(), buffer.size())) > 0)
    {
        out.write(buffer.data(), rd);
    }
    AAsset_close(asset);
    return out.good();
}

std::string TrimCopy(std::string_view text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
    {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(first, last - first + 1));
}

std::string ToLowerAscii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

const char* WireframeModeToString(WireframeMode mode)
{
    switch (mode)
    {
    case WireframeMode::Overlay: return "overlay";
    case WireframeMode::Only: return "only";
    case WireframeMode::Off:
    default: return "off";
    }
}

const char* SurfaceModeToString(SurfaceMode mode)
{
    switch (mode)
    {
    case SurfaceMode::Solid: return "solid";
    case SurfaceMode::Checker: return "checker";
    case SurfaceMode::VertexColor: return "vertex-color";
    case SurfaceMode::Material:
    default: return "material";
    }
}

std::string ExtractStringParam(const std::string& payload, const char* key)
{
    const nlohmann::json parsed = nlohmann::json::parse(payload, nullptr, false);
    if (parsed.is_object())
    {
        const auto it = parsed.find(key);
        if (it != parsed.end() && it->is_string())
        {
            return TrimCopy(it->get_ref<const std::string&>());
        }
        return {};
    }
    if (parsed.is_string())
    {
        return TrimCopy(parsed.get_ref<const std::string&>());
    }
    return TrimCopy(payload);
}

std::optional<bool> ExtractSidebarCollapsed(const std::string& payload, bool currentValue)
{
    const nlohmann::json parsed = nlohmann::json::parse(payload, nullptr, false);
    if (parsed.is_object())
    {
        const auto it = parsed.find("collapsed");
        if (it != parsed.end())
        {
            if (it->is_boolean())
            {
                return it->get<bool>();
            }
            if (it->is_string())
            {
                const std::string v = ToLowerAscii(TrimCopy(it->get_ref<const std::string&>()));
                if (v == "true" || v == "1" || v == "yes")
                    return true;
                if (v == "false" || v == "0" || v == "no")
                    return false;
                if (v == "toggle")
                    return !currentValue;
            }
        }
        return std::nullopt;
    }

    const std::string raw = ToLowerAscii(TrimCopy(payload));
    if (raw == "true" || raw == "1" || raw == "yes")
        return true;
    if (raw == "false" || raw == "0" || raw == "no")
        return false;
    if (raw == "toggle")
        return !currentValue;
    return std::nullopt;
}

} // namespace

AndroidFbxViewerApp& AndroidFbxViewerApp::Instance()
{
    static AndroidFbxViewerApp s_instance;
    return s_instance;
}

void AndroidFbxViewerApp::SetOpenFilePickerCallback(std::function<void()> callback)
{
    openPickerCallback_ = std::move(callback);
}

void AndroidFbxViewerApp::PrepareSampleAssets()
{
    RegisterPreviewCVars();

    if (samplesPrepared_)
        return;

    sampleModels_.clear();
    AAssetManager* mgr = GetAndroidAssetManager();
    const std::filesystem::path root = std::filesystem::path(GPlatform->GetInternalDataPath()) / "sample";

    struct SampleDef
    {
        const char* label;
        const char* assetRel;
        const char* localRel;
    };
    constexpr SampleDef kSamples[] = {
        {"Material UV", "sample/material-uv.fbx", "material-uv.fbx"},
        {"Animated Model", "sample/animation/model.fbx", "animation/model.fbx"},
        {"Cube", "sample/cube.fbx", "cube.fbx"},
        {"Vertex Attributes", "sample/vertex-attributes.fbx", "vertex-attributes.fbx"},
    };

    // Sync companion animation file next to animation/model.fbx so clip scanning picks it up.
    SyncAssetToFile(mgr, "sample/animation/motions.fbx", root / "animation/motions.fbx");

    for (const auto& sample : kSamples)
    {
        const auto localPath = root / sample.localRel;
        if (SyncAssetToFile(mgr, sample.assetRel, localPath))
        {
            sampleModels_.emplace_back(sample.label, localPath);
        }
    }

    if (currentModelPath_.empty() && !sampleModels_.empty())
    {
        currentModelPath_ = sampleModels_.front().second;
    }
    samplesPrepared_ = true;
}

void AndroidFbxViewerApp::RequestOpenModel(const std::string& path)
{
    if (path.empty())
        return;
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pendingOpenPath_ = path;
}

bool AndroidFbxViewerApp::OnSurfaceCreated(CScreenAndroid* screen, ANativeWindow* window)
{
    if (window != nullptr)
    {
        // CScreenAndroid already acquired its own ANativeWindow ref; RenderDeviceVulkan borrows it.
        ANativeWindow_release(window);
    }

    PrepareSampleAssets();

    if (!IRenderDevice::CreateDevice(RendererType::Vulkan, screen))
    {
        if (GLog)
            GLog->Error("AndroidFbxViewerApp: CreateDevice(Vulkan) failed");
        return false;
    }

    if (!EnableGui(screen))
    {
        if (GLog)
            GLog->Error("AndroidFbxViewerApp: EnableGui failed");
        GRenderDevice->Shutdown();
        GRenderDevice = nullptr;
        return false;
    }
    ImGui::GetIO().IniFilename = nullptr;

    PreviewShaders shaders;
    shaders.sourceRoot = "fbxviewer.vulkan";

    std::string error;
    if (!controller_.Initialize(true, savedStyle_, std::move(shaders), {}, {}, error))
    {
        if (GLog)
            GLog->Error("AndroidFbxViewerApp: PreviewController::Initialize failed: %s", error.c_str());
        GuiCleanup();
        GRenderDevice->Shutdown();
        GRenderDevice = nullptr;
        return false;
    }

    auto& uiState = controller_.UiState();
    uiState.collapsibleSidebar = true;
    uiState.sidebarCollapsed = sidebarCollapsed_;
    uiState.sampleModels = sampleModels_;

    if (!currentModelPath_.empty())
    {
        controller_.OpenModelNow(currentModelPath_);
        if (hasSavedCamera_)
        {
            controller_.Session().orbit = savedOrbit_;
            controller_.Session().modelRotation = savedRotation_;
        }
    }

    if (GEventDisPatcher != nullptr)
    {
        GEventDisPatcher->AddTouchEventListener(this);
    }

    initialized_ = true;
    if (GLog)
        GLog->Info("AndroidFbxViewerApp: Vulkan FBXViewer ready (%dx%d)",
                   screen->GetSize().Width, screen->GetSize().Height);
    return true;
}

void AndroidFbxViewerApp::OnSurfaceChanged(CScreenAndroid* screen, ANativeWindow* window, int width, int height)
{
    if (window != nullptr)
    {
        ANativeWindow_release(window);
    }
    (void)screen;
    if (GRenderDevice != nullptr && width > 0 && height > 0)
    {
        GRenderDevice->ResizeFrameBuffer(static_cast<uint>(width), static_cast<uint>(height));
    }
}

void AndroidFbxViewerApp::OnSurfaceDestroyed(CScreenAndroid*)
{
    if (GEventDisPatcher != nullptr)
    {
        GEventDisPatcher->RemoveTouchEventListener(this);
    }
    pointers_.clear();
    pointerOrder_.clear();
    uiOwnsTouch_ = false;

    if (initialized_)
    {
        if (const auto* model = controller_.Session().Model())
        {
            currentModelPath_ = model->path;
            savedOrbit_ = controller_.Session().orbit;
            savedRotation_ = controller_.Session().modelRotation;
            hasSavedCamera_ = true;
        }
        savedStyle_ = controller_.Style();
        sidebarCollapsed_ = controller_.UiState().sidebarCollapsed;
        initialized_ = false;
    }

    if (GRenderDevice != nullptr)
    {
        GRenderDevice->PrepareForShutdown();
    }
    controller_.Shutdown();
    GuiCleanup();
    if (GRenderDevice != nullptr)
    {
        GRenderDevice->Shutdown();
        GRenderDevice = nullptr;
    }
}

void AndroidFbxViewerApp::OnFrame(float dt)
{
    if (!initialized_ || GRenderDevice == nullptr)
        return;

    {
        std::string nextPath;
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            if (!pendingOpenPath_.empty())
            {
                nextPath.swap(pendingOpenPath_);
            }
        }
        if (!nextPath.empty())
        {
            controller_.QueueOpenModel(std::filesystem::u8path(nextPath));
            hasSavedCamera_ = false;
        }
    }

    controller_.Update(dt);

    uint width = 0, height = 0;
    GRenderDevice->GetFrameBufferSize(width, height);
    if (width == 0 || height == 0)
        return;

    const float density = CPlatform::MainScreen != nullptr
        ? static_cast<CScreenAndroid*>(CPlatform::MainScreen)->GetDensity()
        : 1.0f;

    const auto actions = controller_.Render(width, height, density);
    if (actions.openDialog && openPickerCallback_)
    {
        openPickerCallback_();
    }

    GuiRender();
    GRenderDevice->Present();
}

bool AndroidFbxViewerApp::IsUiTouchTarget(float x, float y) const
{
    const auto& uiState = controller_.UiState();
    if (uiState.uvView || controller_.Console().IsOpen())
        return true;

    const auto* gui = ImGui::GetCurrentContext();
    if (gui != nullptr && !gui->OpenPopupStack.empty())
        return true;

    if (!controller_.PointInViewport(x, y))
        return true;

    const auto& btn = uiState.menuButtonRect;
    if (btn[2] > btn[0] && btn[3] > btn[1])
    {
        constexpr float pad = 16.0f;
        if (x >= btn[0] - pad && x <= btn[2] + pad && y >= btn[1] - pad && y <= btn[3] + pad)
            return true;
    }

    return gui != nullptr && ImGui::GetIO().WantCaptureMouse;
}

void AndroidFbxViewerApp::OnTouchEvent(const TouchEvent& event)
{
    if (!initialized_)
        return;

    const float density = CPlatform::MainScreen != nullptr
        ? static_cast<CScreenAndroid*>(CPlatform::MainScreen)->GetDensity()
        : 1.0f;

    switch (event.Type)
    {
    case TouchEvent::TouchDown:
    {
        const bool wasEmpty = pointers_.empty();
        if (pointers_.find(event.PointerId) == pointers_.end())
            pointerOrder_.push_back(event.PointerId);
        pointers_[event.PointerId] = {event.xPos, event.yPos};

        if (wasEmpty)
        {
            uiOwnsTouch_ = IsUiTouchTarget(event.xPos, event.yPos);
        }
        if (uiOwnsTouch_)
        {
            ImGuiAndroid_HandleTouch(event);
        }
        break;
    }

    case TouchEvent::TouchMove:
    {
        if (uiOwnsTouch_)
        {
            ImGuiAndroid_HandleTouch(event);
            break;
        }
        auto it = pointers_.find(event.PointerId);
        if (it == pointers_.end())
            break;

        if (pointerOrder_.size() == 1)
        {
            const float dx = event.xPos - it->second.first;
            const float dy = event.yPos - it->second.second;
            it->second = {event.xPos, event.yPos};
            if (controller_.CanStartViewportInput())
            {
                controller_.ApplyDrag(PreviewDrag::Model, dx, dy, controller_.Ui().DpiScale());
            }
        }
        else if (pointerOrder_.size() >= 2)
        {
            const auto p0 = pointers_[pointerOrder_[0]];
            const auto p1 = pointers_[pointerOrder_[1]];
            const float prevCx = 0.5f * (p0.first + p1.first);
            const float prevCy = 0.5f * (p0.second + p1.second);
            const float prevDist = std::hypot(p1.first - p0.first, p1.second - p0.second);

            it->second = {event.xPos, event.yPos};

            const auto n0 = pointers_[pointerOrder_[0]];
            const auto n1 = pointers_[pointerOrder_[1]];
            const float nextCx = 0.5f * (n0.first + n1.first);
            const float nextCy = 0.5f * (n0.second + n1.second);
            const float nextDist = std::hypot(n1.first - n0.first, n1.second - n0.second);

            if (controller_.CanStartViewportInput())
            {
                controller_.ApplyDrag(PreviewDrag::Pan, nextCx - prevCx, nextCy - prevCy, controller_.Ui().DpiScale());
                if (prevDist > 1.0f)
                {
                    const float zoomStep = (nextDist - prevDist) / (80.0f * (density > 0.0f ? density : 1.0f));
                    controller_.Zoom(zoomStep);
                }
            }
        }
        break;
    }

    case TouchEvent::TouchUp:
    case TouchEvent::TouchCancel:
    {
        if (uiOwnsTouch_)
        {
            ImGuiAndroid_HandleTouch(event);
        }
        pointers_.erase(event.PointerId);
        pointerOrder_.erase(std::remove(pointerOrder_.begin(), pointerOrder_.end(), event.PointerId),
                            pointerOrder_.end());
        if (pointers_.empty())
        {
            uiOwnsTouch_ = false;
        }
        break;
    }
    }
}

std::string AndroidFbxViewerApp::BuildStateJson() const
{
    using nlohmann::json;

    std::optional<std::string> modelPath;
    if (initialized_)
    {
        if (const auto* model = controller_.Session().Model())
        {
            modelPath = model->path.u8string();
        }
    }
    else if (!currentModelPath_.empty())
    {
        modelPath = currentModelPath_.u8string();
    }

    const PreviewStyle style = initialized_ ? controller_.Style() : savedStyle_;
    const bool collapsed = initialized_ ? controller_.UiState().sidebarCollapsed : sidebarCollapsed_;

    json samples = json::array();
    for (const auto& entry : sampleModels_)
    {
        samples.push_back(entry.first);
    }

    const json state{
        {"initialized", initialized_},
        {"model_path", modelPath ? json(*modelPath) : json(nullptr)},
        {"wireframe", WireframeModeToString(style.wireframe)},
        {"surface", SurfaceModeToString(style.surface)},
        {"sidebar_collapsed", collapsed},
        {"samples", std::move(samples)},
    };
    return state.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool AndroidFbxViewerApp::OnMessage(const Aurora::AndroidMessage& message, Aurora::AndroidMessageReply& reply)
{
    using nlohmann::json;

    if (message.command == "get_state")
    {
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "open_model")
    {
        if (!initialized_)
        {
            reply = AndroidMessageReply::Error("not_ready", "Renderer is not initialized yet.");
            return true;
        }

        const std::string requested = ExtractStringParam(message.payload, "path");
        if (requested.empty() || requested.find('\0') != std::string::npos)
        {
            reply = AndroidMessageReply::Error("invalid_path", "Expected a non-empty model path.");
            return true;
        }

        std::filesystem::path resolved = std::filesystem::u8path(requested);
        if (resolved.is_relative() && GPlatform != nullptr)
        {
            const std::filesystem::path internalRoot = std::filesystem::path(GPlatform->GetInternalDataPath());
            const std::filesystem::path candidateDirect = internalRoot / resolved;
            const std::filesystem::path candidateSample = internalRoot / "sample" / resolved;
            std::error_code ec;
            if (std::filesystem::exists(candidateDirect, ec))
            {
                resolved = candidateDirect;
            }
            else if (std::filesystem::exists(candidateSample, ec))
            {
                resolved = candidateSample;
            }
            else
            {
                resolved = candidateDirect;
            }
        }

        if (!controller_.OpenModelNow(resolved))
        {
            const std::string& err = controller_.UiState().error;
            reply = AndroidMessageReply::Error(
                "model_load_failed",
                err.empty() ? "Failed to open model." : err);
            return true;
        }

        currentModelPath_ = resolved;
        hasSavedCamera_ = false;
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "open_sample")
    {
        if (!initialized_)
        {
            reply = AndroidMessageReply::Error("not_ready", "Renderer is not initialized yet.");
            return true;
        }

        PrepareSampleAssets();

        std::string target = ExtractStringParam(message.payload, "name");
        if (target.empty())
        {
            const json parsed = json::parse(message.payload, nullptr, false);
            if (parsed.is_object())
            {
                const auto idxIt = parsed.find("index");
                if (idxIt != parsed.end() && idxIt->is_number_integer())
                {
                    target = std::to_string(idxIt->get<int>());
                }
            }
        }

        if (target.empty())
        {
            reply = AndroidMessageReply::Error("invalid_sample", "Expected sample name or index.");
            return true;
        }

        const std::string lowerTarget = ToLowerAscii(target);
        std::optional<std::filesystem::path> matched;

        std::size_t numericIdx = 0;
        const auto* endPtr = target.data() + target.size();
        const auto parseRes = std::from_chars(target.data(), endPtr, numericIdx);
        if (parseRes.ec == std::errc{} && parseRes.ptr == endPtr && numericIdx < sampleModels_.size())
        {
            matched = sampleModels_[numericIdx].second;
        }
        else
        {
            for (const auto& sample : sampleModels_)
            {
                if (ToLowerAscii(sample.first) == lowerTarget ||
                    ToLowerAscii(sample.second.filename().u8string()) == lowerTarget ||
                    ToLowerAscii(sample.second.stem().u8string()) == lowerTarget)
                {
                    matched = sample.second;
                    break;
                }
            }
        }

        if (!matched)
        {
            std::string available;
            for (std::size_t i = 0; i < sampleModels_.size(); ++i)
            {
                if (i > 0)
                    available += ", ";
                available += sampleModels_[i].first;
            }
            reply = AndroidMessageReply::Error(
                "sample_not_found",
                "Unknown sample '" + target + "'. Available: " + available);
            return true;
        }

        if (!controller_.OpenModelNow(*matched))
        {
            const std::string& err = controller_.UiState().error;
            reply = AndroidMessageReply::Error(
                "model_load_failed",
                err.empty() ? "Failed to open sample model." : err);
            return true;
        }

        currentModelPath_ = *matched;
        hasSavedCamera_ = false;
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "set_wireframe")
    {
        if (!initialized_)
        {
            reply = AndroidMessageReply::Error("not_ready", "Renderer is not initialized yet.");
            return true;
        }

        const std::string mode = ToLowerAscii(ExtractStringParam(message.payload, "mode"));
        if (mode == "off")
        {
            controller_.SetWireframe(WireframeMode::Off);
        }
        else if (mode == "overlay")
        {
            controller_.SetWireframe(WireframeMode::Overlay);
        }
        else if (mode == "only")
        {
            controller_.SetWireframe(WireframeMode::Only);
        }
        else
        {
            reply = AndroidMessageReply::Error("invalid_mode", "Expected mode off, overlay, or only.");
            return true;
        }

        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "set_sidebar")
    {
        const bool current = initialized_ ? controller_.UiState().sidebarCollapsed : sidebarCollapsed_;
        const std::optional<bool> collapsed = ExtractSidebarCollapsed(message.payload, current);
        if (!collapsed.has_value())
        {
            reply = AndroidMessageReply::Error("invalid_params", "Expected collapsed boolean or 'toggle'.");
            return true;
        }

        sidebarCollapsed_ = *collapsed;
        if (initialized_)
        {
            controller_.UiState().sidebarCollapsed = *collapsed;
        }
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "align_view")
    {
        if (!initialized_)
        {
            reply = AndroidMessageReply::Error("not_ready", "Renderer is not initialized yet.");
            return true;
        }

        const std::string axisName = ToLowerAscii(ExtractStringParam(message.payload, "axis"));
        constexpr std::pair<const char*, PreviewAxis> kAxes[] = {
            {"front", PreviewAxis::Front},
            {"back", PreviewAxis::Back},
            {"top", PreviewAxis::Top},
            {"bottom", PreviewAxis::Bottom},
            {"left", PreviewAxis::Left},
            {"right", PreviewAxis::Right},
        };

        std::optional<PreviewAxis> matched;
        for (const auto& [name, axis] : kAxes)
        {
            if (axisName == name)
            {
                matched = axis;
                break;
            }
        }
        if (!matched.has_value())
        {
            reply = AndroidMessageReply::Error(
                "invalid_axis", "Expected axis front, back, top, bottom, left, or right.");
            return true;
        }

        controller_.AlignView(*matched);
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "fit_view")
    {
        if (!initialized_)
        {
            reply = AndroidMessageReply::Error("not_ready", "Renderer is not initialized yet.");
            return true;
        }

        controller_.FitView();
        reply = AndroidMessageReply::Ok(BuildStateJson());
        return true;
    }

    if (message.command == "help")
    {
        const json result{
            {"app_commands", {"get_state", "open_model", "open_sample", "set_wireframe", "set_sidebar", "align_view", "fit_view"}},
            {"engine_commands", {"ping", "console", "cmd", "help"}},
            {"usage", "Send --es cmd <command> [--es payload <json>] or --es console \"<line>\"."},
        };
        reply = AndroidMessageReply::Ok(result.dump(-1, ' ', false, json::error_handler_t::replace));
        return true;
    }

    return false;
}

} // namespace FbxViewer
