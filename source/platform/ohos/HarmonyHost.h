#pragma once

#include "Scene/Input.h"
#include "System/Platform.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

struct NativeResourceManager;
struct NativeWindow;

namespace Aurora
{

class MobileAgentSocketServer;
struct FramePixels;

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
    std::function<void()> coreStarted;
    std::function<void()> coreStopping;
    std::function<bool(CScreen*, float)> surfaceReady;
    std::function<void(int, int)> resize;
    std::function<void()> surfaceLost;
    std::function<void()> cancelInput;
    std::function<void(float)> frame;
    std::function<bool(FramePixels& outPixels, bool includeUi, std::string& error)> captureFrame;
    std::function<bool(std::string& error)> renderDiagnosticFrame;
    std::function<void()> requestQuit;
};

class HarmonyHost
{
public:
    HarmonyHost();
    ~HarmonyHost();
    bool Start(NativeResourceManager* resources, const std::string& files, const std::string& cache,
        HarmonyHostCallbacks callbacks,
        const std::string& agentMode = "dev",
        const std::string& agentSocket = "aurora_agent");
    void Stop();
    void SetForeground(bool foreground);
    void SurfaceCreated(uint64_t id);
    bool SurfaceChanged(uint64_t id, int width, int height, float density);
    void SurfaceDestroyed(uint64_t id);
    void Touch(TouchEvent event);
    void RequestFrame();
    std::string DispatchAgentRequestJson(const std::string& requestJson, int timeoutMs = 30000);

private:
    struct HostCommand
    {
        std::function<void()> run;
        std::shared_ptr<std::promise<std::string>> agentPromise;
    };

    bool Invoke(std::function<bool()> callback);
    void ExecuteSingleFrame(float dt);
    std::string ProcessAgentRequestJson(const std::string& requestJson);
    void DrainPendingCommands();
    void WorkerLoop();
    void ReleaseSurface();

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<HostCommand> commands_;
    std::thread worker_;
    bool stopping_ = false;
    bool framePending_ = false;

    std::string files_;
    std::string cache_;
    float density_ = 1.0f;
    std::string agentMode_ = "dev";
    std::string agentSocketSpec_ = "aurora_agent";
    std::unique_ptr<MobileAgentSocketServer> agentSocket_;

    HarmonyHostCallbacks callbacks_;
    HarmonyScreen screen_;
    uint64_t surfaceId_ = 0;
    bool foreground_ = false;
    bool surfaceReady_ = false;
    bool resetFrameTime_ = true;
};

} // namespace Aurora
