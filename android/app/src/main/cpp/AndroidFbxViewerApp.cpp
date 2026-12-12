#include "AndroidFbxViewerApp.h"

#include "AndroidFileSystem.h"
#include "Core/Log.h"
#include "GuiAndroid.h"
#include "Render/Gui.h"
#include "Render/Renderer.h"
#include "System/Platform.h"
#include "imgui.h"
#include "imgui/imgui_internal.h"

#include <android/asset_manager.h>
#include <cmath>
#include <fstream>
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

} // namespace FbxViewer
