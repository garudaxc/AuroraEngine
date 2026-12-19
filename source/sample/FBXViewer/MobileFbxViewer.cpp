#include "MobileFbxViewer.h"

#include "GuiTouch.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/Gui.h"
#include "Render/Renderer.h"
#include "System/Platform.h"
#include "imgui.h"
#include "imgui/imgui_internal.h"

#include <algorithm>
#include <cmath>

namespace FbxViewer
{
using namespace Aurora;

void MobileFbxViewer::SetOpenFilePickerCallback(std::function<void()> callback)
{
    openPickerCallback_ = std::move(callback);
}

void MobileFbxViewer::PrepareSampleAssets(const SampleCopy& copy)
{
    RegisterPreviewCVars();

    if (samplesPrepared_)
        return;

    sampleModels_.clear();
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
    copy("sample/animation/motions.fbx", root / "animation/motions.fbx");

    for (const auto& sample : kSamples)
    {
        const auto localPath = root / sample.localRel;
        if (copy(sample.assetRel, localPath))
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

void MobileFbxViewer::RequestOpenModel(const std::string& path)
{
    if (path.empty())
        return;
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pendingOpenPath_ = path;
}

bool MobileFbxViewer::OnSurfaceCreated(CScreen* screen, float density)
{
    density_ = density;
    if (!IRenderDevice::CreateDevice(RendererType::Vulkan, screen))
    {
        if (GLog)
            GLog->Error("MobileFbxViewer: CreateDevice(Vulkan) failed");
        return false;
    }

    if (!EnableGui(screen))
    {
        if (GLog)
            GLog->Error("MobileFbxViewer: EnableGui failed");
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
            GLog->Error("MobileFbxViewer: PreviewController::Initialize failed: %s", error.c_str());
        GuiCleanup();
        GRenderDevice->Shutdown();
        GRenderDevice = nullptr;
        return false;
    }

    auto& uiState = controller_.UiState();
    uiState.canOpenFile = static_cast<bool>(openPickerCallback_);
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
        GLog->Info("MobileFbxViewer: Vulkan FBXViewer ready (%dx%d)",
                   screen->GetSize().Width, screen->GetSize().Height);
    return true;
}

void MobileFbxViewer::OnSurfaceChanged(int width, int height)
{
    if (GRenderDevice != nullptr && width > 0 && height > 0)
    {
        GRenderDevice->ResizeFrameBuffer(static_cast<uint>(width), static_cast<uint>(height));
    }
}

void MobileFbxViewer::OnSurfaceDestroyed()
{
    if (GEventDisPatcher != nullptr)
    {
        GEventDisPatcher->RemoveTouchEventListener(this);
    }
    ResetTouch();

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

void MobileFbxViewer::OnFrame(float dt)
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

    Profiler& profiler = Profiler::Get();
    profiler.BeginFrame();
    {
        GA_PROFILE_SCOPE_CAT("Frame", ProfileCategory::Frame);
        {
            GA_PROFILE_SCOPE_CAT("App::OnUpdate", ProfileCategory::Update);
            controller_.Update(dt);
        }

        uint width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        if (width == 0 || height == 0)
        {
            profiler.EndFrame();
            return;
        }

        PreviewUiActions actions;
        {
            GA_PROFILE_SCOPE_CAT("App::OnRender", ProfileCategory::Render);
            actions = controller_.Render(width, height, density_);
        }
        if (actions.openDialog && openPickerCallback_)
        {
            openPickerCallback_();
        }

        {
            GA_PROFILE_SCOPE_CAT("GuiRender", ProfileCategory::UI);
            GuiRender();
        }
        {
            GA_PROFILE_SCOPE_CAT("Present", ProfileCategory::Present);
            GRenderDevice->Present();
        }
    }
    const PresentationStats ps = GRenderDevice->GetPresentationStats();
    profiler.SetPresentationStats(ps.queued, ps.skipped);
    profiler.EndFrame();
}

bool MobileFbxViewer::IsUiTouchTarget(float x, float y) const
{
    const auto& uiState = controller_.UiState();
    if (uiState.uvView || controller_.Console().IsOpen())
        return true;

    const auto* gui = ImGui::GetCurrentContext();
    if (gui != nullptr && !gui->OpenPopupStack.empty())
        return true;

    if (!controller_.PointInViewport(x, y))
        return true;

    if (controller_.PointOverUiOverlay(x, y, 16.0f))
        return true;

    return gui != nullptr && ImGui::GetIO().WantCaptureMouse;
}

void MobileFbxViewer::OnTouchEvent(const TouchEvent& event)
{
    if (!initialized_)
        return;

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
            ImGuiTouch_HandleTouch(event);
        }
        break;
    }

    case TouchEvent::TouchMove:
    {
        if (uiOwnsTouch_)
        {
            ImGuiTouch_HandleTouch(event);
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
                    const float zoomStep = (nextDist - prevDist) / (80.0f * (density_ > 0.0f ? density_ : 1.0f));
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
            ImGuiTouch_HandleTouch(event);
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

void MobileFbxViewer::ResetTouch()
{
    pointers_.clear();
    pointerOrder_.clear();
    uiOwnsTouch_ = false;
    ImGuiTouch_Reset();
}

} // namespace FbxViewer
