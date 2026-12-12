#pragma once

#include "Core/stdheader.h"
#include "Core/Timer.h"
#include "Scene/Input.h"
#include "System/Platform.h"

#include <android/asset_manager.h>
#include <android/native_window.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

namespace Aurora
{

class CScreenAndroid : public CScreen
{
public:
    CScreenAndroid() = default;
    ~CScreenAndroid();

    CScreenAndroid(const CScreenAndroid&) = delete;
    CScreenAndroid& operator=(const CScreenAndroid&) = delete;

    void SetNativeWindow(ANativeWindow* window);
    ANativeWindow* GetNativeWindow() const { return mWindow; }

    void SetDisplayMetrics(float density, int32 dpi);
    float GetDensity() const { return mDensity; }
    int32 GetDpi() const { return mDpi; }

private:
    ANativeWindow* mWindow = nullptr;
    float mDensity = 1.0f;
    int32 mDpi = 160;
};

struct AndroidMessage
{
    String command;
    String payload;
};

struct AndroidMessageReply
{
    bool ok = true;
    String errorCode;
    String errorMessage;
    String resultJson = "{}";

    static AndroidMessageReply Ok(String jsonResult = "{}");
    static AndroidMessageReply Error(String code, String message);
};

String FormatAndroidMessageReplyJson(const AndroidMessageReply& reply);

struct AndroidHostCallbacks
{
    std::function<bool(CScreenAndroid* screen, ANativeWindow* window)> onSurfaceCreated;
    std::function<void(CScreenAndroid* screen, ANativeWindow* window, int width, int height)> onSurfaceChanged;
    std::function<void(CScreenAndroid* screen)> onSurfaceDestroyed;
    std::function<void(float dt)> onFrame;
    // Runs on the AndroidHost worker thread; return true if handled and reply is populated.
    std::function<bool(const AndroidMessage& message, AndroidMessageReply& reply)> onMessage;
};

class AndroidHost
{
public:
    static AndroidHost& Instance();

    void SetCallbacks(AndroidHostCallbacks callbacks);

    void OnAppCreate(AAssetManager* assetManager,
                     const String& internalDataPath,
                     const String& cachePath,
                     float density,
                     int32 dpi);
    void OnAppDestroy();
    void OnResume();
    void OnPause();

    // Takes ownership of one ANativeWindow reference (+1 from ANativeWindow_fromSurface).
    void OnSurfaceCreated(ANativeWindow* window);
    void OnSurfaceChanged(ANativeWindow* window, int width, int height);
    void OnSurfaceDestroyed();

    void OnTouch(const TouchEvent& event);
    void OnKey(const KeyEvent& event);
    AndroidMessageReply SendMessage(const AndroidMessage& message, int timeoutMs = 5000);

private:
    AndroidHost() = default;
    ~AndroidHost();

    AndroidHost(const AndroidHost&) = delete;
    AndroidHost& operator=(const AndroidHost&) = delete;

    enum class CommandType
    {
        Resume,
        Pause,
        SurfaceCreated,
        SurfaceChanged,
        SurfaceDestroyed,
        Touch,
        Key,
        Message,
        AppDestroy,
    };

    struct Command
    {
        CommandType type = CommandType::Resume;
        ANativeWindow* window = nullptr;
        int width = 0;
        int height = 0;
        TouchEvent touch{};
        KeyEvent key{};
        AndroidMessage message;
        std::shared_ptr<std::promise<void>> fence;
        std::shared_ptr<std::promise<AndroidMessageReply>> messagePromise;
    };

    void WorkerLoop(std::shared_ptr<std::promise<void>> startupFence);
    void HandleCommand(Command& cmd, bool& outQuit);
    AndroidMessageReply ProcessMessage(const AndroidMessage& message);
    void TeardownSurface();
    void DrainAndReleasePendingCommands();

    std::mutex mQueueMutex;
    std::condition_variable mQueueCond;
    std::deque<Command> mQueue;

    std::thread mWorkerThread;
    bool mWorkerRunning = false;
    bool mResumed = false;
    bool mSurfaceReady = false;
    bool mCoreStarted = false;

    CScreenAndroid mScreen;
    Timer mTimer;
    AndroidHostCallbacks mCallbacks;
};

}  // namespace Aurora
