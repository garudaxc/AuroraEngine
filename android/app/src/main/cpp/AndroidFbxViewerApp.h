#pragma once

#include "AndroidHost.h"
#include "FbxPreviewController.h"
#include "Scene/Input.h"

#include <android/native_window.h>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace FbxViewer
{

class AndroidFbxViewerApp final : public Aurora::TouchEventListener
{
public:
    static AndroidFbxViewerApp& Instance();

    void SetOpenFilePickerCallback(std::function<void()> callback);
    void PrepareSampleAssets();
    void RequestOpenModel(const std::string& path);

    bool OnSurfaceCreated(Aurora::CScreenAndroid* screen, ANativeWindow* window);
    void OnSurfaceChanged(Aurora::CScreenAndroid* screen, ANativeWindow* window, int width, int height);
    void OnSurfaceDestroyed(Aurora::CScreenAndroid* screen);
    void OnFrame(float dt);

    void OnTouchEvent(const Aurora::TouchEvent& event) override;
    bool OnMessage(const Aurora::AndroidMessage& message, Aurora::AndroidMessageReply& reply);

private:
    AndroidFbxViewerApp() = default;
    ~AndroidFbxViewerApp() override = default;

    AndroidFbxViewerApp(const AndroidFbxViewerApp&) = delete;
    AndroidFbxViewerApp& operator=(const AndroidFbxViewerApp&) = delete;

    bool IsUiTouchTarget(float x, float y) const;
    std::string BuildStateJson() const;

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

    std::unordered_map<Aurora::int32, std::pair<float, float>> pointers_;
    std::vector<Aurora::int32> pointerOrder_;
    bool uiOwnsTouch_ = false;
};

} // namespace FbxViewer
