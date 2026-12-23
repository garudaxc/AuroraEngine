#pragma once

#include "Core/CheckpointRegistry.h"
#include "Core/InspectHub.h"
#include "FbxPreviewController.h"
#include "Scene/Input.h"
#include "tinygltf/json.hpp"

#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Aurora
{
class AgentServer;
class CScreen;
struct FramePixels;
}

namespace FbxViewer
{

class MobileFbxViewer : public Aurora::TouchEventListener
{
public:
    using SampleCopy = std::function<bool(const char*, const std::filesystem::path&)>;

    void SetOpenFilePickerCallback(std::function<void()> callback);
    void PrepareSampleAssets(const SampleCopy& copy);
    void RequestOpenModel(const std::string& path);

    bool OnSurfaceCreated(Aurora::CScreen* screen, float density);
    void OnSurfaceChanged(int width, int height);
    void OnSurfaceDestroyed();
    void OnFrame(float dt);
    bool CaptureFrame(Aurora::FramePixels& outPixels, bool includeUi, std::string& error);
    bool RenderDiagnosticFrame(std::string& error);
    bool IsInitialized() const { return initialized_; }
    void ResetTouch();
    void OnTouchEvent(const Aurora::TouchEvent& event) override;

    nlohmann::json BuildStateJsonObject() const;
    std::string BuildStateJson() const;

    void RegisterAgentBindings(Aurora::AgentServer& server);
    void UnregisterAgentBindings(Aurora::AgentServer& server);

protected:
    bool OpenModelPathNow(const std::string& requested, std::string& outErrorCode, std::string& outErrorMessage);
    bool OpenSampleTargetNow(const std::string& target, std::string& outErrorCode, std::string& outErrorMessage);
    bool SetWireframeByName(const std::string& raw, std::string& outErrorMessage);
    bool SetSurfaceByName(const std::string& raw, std::string& outErrorMessage);
    bool SetSidebarCollapsed(bool collapsed);
    bool AlignViewByName(const std::string& raw, std::string& outErrorMessage);
    bool FitViewNow(std::string& outErrorMessage);

    PreviewController controller_;
    std::function<void()> openPickerCallback_;
    SampleCopy sampleCopy_;

    std::mutex pendingMutex_;
    std::string pendingOpenPath_;

    std::vector<std::pair<std::string, std::filesystem::path>> sampleModels_;
    std::filesystem::path currentModelPath_;
    bool samplesPrepared_ = false;
    bool initialized_ = false;

    bool hasSavedCamera_ = false;
    PreviewOrbit savedOrbit_{};
    Aurora::Quaternionf savedRotation_ = Aurora::Quaternionf::IDENTITY;
    PreviewStyle savedStyle_{};
    bool sidebarCollapsed_ = false;

private:
    bool IsUiTouchTarget(float x, float y) const;
    float density_ = 1.0f;
    std::unordered_map<Aurora::int32, std::pair<float, float>> pointers_;
    std::vector<Aurora::int32> pointerOrder_;
    bool uiOwnsTouch_ = false;

    Aurora::ScopedInspectNode inspectNode_;
    Aurora::ScopedCheckpointProvider checkpointProvider_;
};

} // namespace FbxViewer
