#pragma once

#include "AndroidHost.h"
#include "MobileFbxViewer.h"

namespace FbxViewer
{

class AndroidFbxViewerApp final : public MobileFbxViewer
{
public:
    static AndroidFbxViewerApp& Instance();

    void PrepareSampleAssets();
    bool OnSurfaceCreated(Aurora::CScreenAndroid* screen, ANativeWindow* window);
    void OnSurfaceChanged(Aurora::CScreenAndroid* screen, ANativeWindow* window, int width, int height);
    void OnSurfaceDestroyed(Aurora::CScreenAndroid* screen);
    bool OnMessage(const Aurora::AndroidMessage& message, Aurora::AndroidMessageReply& reply);

private:
    AndroidFbxViewerApp() = default;
    std::string BuildStateJson() const;
};

} // namespace FbxViewer
