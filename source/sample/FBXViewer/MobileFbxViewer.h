#pragma once

#include "FbxPreviewController.h"
#include "Scene/Input.h"

#include <filesystem>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Aurora
{
class CScreen;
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
    void ResetTouch();
    void OnTouchEvent(const Aurora::TouchEvent& event) override;

protected:
    PreviewController controller_;
    std::function<void()> openPickerCallback_;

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
};

} // namespace FbxViewer
