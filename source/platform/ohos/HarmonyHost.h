#pragma once

#include "Scene/Input.h"
#include "System/Platform.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

struct NativeResourceManager;
struct NativeWindow;

namespace Aurora
{

class HarmonyScreen final : public CScreen
{
public:
    NativeWindow* NativeWindowHandle() const { return window_; }

private:
    friend class HarmonyHost;
    NativeWindow* window_ = nullptr;
};

struct HarmonyHostCallbacks
{
    std::function<bool(CScreen*, float)> surfaceReady;
    std::function<void(int, int)> resize;
    std::function<void()> surfaceLost;
    std::function<void()> cancelInput;
    std::function<void(float)> frame;
};

class HarmonyHost
{
public:
    ~HarmonyHost();
    bool Start(NativeResourceManager* resources, const std::string& files, const std::string& cache,
        HarmonyHostCallbacks callbacks);
    void Stop();
    void SetForeground(bool foreground);
    void SurfaceCreated(uint64_t id);
    bool SurfaceChanged(uint64_t id, int width, int height, float density);
    void SurfaceDestroyed(uint64_t id);
    void Touch(TouchEvent event);
    void RequestFrame();

private:
    bool Invoke(std::function<bool()> callback);
    void WorkerLoop();
    void ReleaseSurface();

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> commands_;
    std::thread worker_;
    bool stopping_ = false;
    bool framePending_ = false;

    HarmonyHostCallbacks callbacks_;
    HarmonyScreen screen_;
    uint64_t surfaceId_ = 0;
    bool foreground_ = false;
    bool surfaceReady_ = false;
    bool resetFrameTime_ = true;
};
}
