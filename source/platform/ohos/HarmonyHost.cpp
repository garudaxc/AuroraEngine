#include "HarmonyHost.h"
#include "HarmonyPlatform.h"

#include "Core/Config.h"
#include "Core/CmdSystem.h"
#include "Core/Log.h"
#include "Core/Timer.h"
#include <native_window/external_window.h>

#include <algorithm>
#include <future>
#include <utility>

namespace Aurora
{
namespace
{
class HarmonyEventDispatcher final : public EventDispatcher
{
public:
    void OnTouch(const TouchEvent& event) { DispatchTouchEvent(event); }
};

HarmonyEventDispatcher dispatcher;
}

EventDispatcher* GEventDisPatcher = &dispatcher;

HarmonyHost::~HarmonyHost() { Stop(); }

bool HarmonyHost::Start(NativeResourceManager* resources, const std::string& files, const std::string& cache,
    HarmonyHostCallbacks callbacks)
{
    if (worker_.joinable() || !resources || files.empty() || cache.empty())
        return false;
    stopping_ = false;
    framePending_ = false;
    callbacks_ = std::move(callbacks);
    GPlatform->SetAppPaths(files, cache);
    SetHarmonyResources(resources);
    try
    {
        worker_ = std::thread(&HarmonyHost::WorkerLoop, this);
    }
    catch (...)
    {
        SetHarmonyResources(nullptr);
        throw;
    }
    return true;
}

void HarmonyHost::Stop()
{
    {
        std::lock_guard lock(mutex_);
        if (!worker_.joinable())
            return;
        stopping_ = true;
    }
    wake_.notify_one();
    worker_.join();
    SetHarmonyResources(nullptr);
    callbacks_ = {};
}

bool HarmonyHost::Invoke(std::function<bool()> callback)
{
    auto completion = std::make_shared<std::promise<bool>>();
    auto result = completion->get_future();
    {
        std::lock_guard lock(mutex_);
        if (!worker_.joinable() || stopping_)
            return false;
        commands_.emplace_back([completion, callback = std::move(callback)] {
            try
            {
                completion->set_value(callback());
            }
            catch (const std::exception& error)
            {
                GLog->Error("HarmonyOS host command failed: %s", error.what());
                completion->set_value(false);
            }
        });
    }
    wake_.notify_one();
    return result.get();
}

void HarmonyHost::SetForeground(bool foreground)
{
    Invoke([this, foreground] {
        foreground_ = foreground;
        resetFrameTime_ = true;
        if (!foreground && callbacks_.cancelInput)
            callbacks_.cancelInput();
        return true;
    });
}

void HarmonyHost::SurfaceCreated(uint64_t id)
{
    Invoke([this, id] {
        if (surfaceId_ != id)
        {
            ReleaseSurface();
            surfaceId_ = id;
        }
        return true;
    });
}

bool HarmonyHost::SurfaceChanged(uint64_t id, int width, int height, float density)
{
    return Invoke([this, id, width, height, density] {
        if (id == 0 || id != surfaceId_)
            return false;
        screen_.mScreenSize.Width = std::max(width, 0);
        screen_.mScreenSize.Height = std::max(height, 0);
        resetFrameTime_ = true;
        if (width <= 0 || height <= 0)
            return true;
        if (surfaceReady_)
        {
            if (callbacks_.resize)
                callbacks_.resize(width, height);
            return true;
        }
        const int32_t status = OH_NativeWindow_CreateNativeWindowFromSurfaceId(id, &screen_.window_);
        if (status != 0 || !screen_.window_)
        {
            GLog->Error("HarmonyOS native window creation failed (%d)", status);
            return false;
        }
        CPlatform::MainScreen = &screen_;
        surfaceReady_ = callbacks_.surfaceReady && callbacks_.surfaceReady(&screen_, density);
        if (!surfaceReady_)
            ReleaseSurface();
        return surfaceReady_;
    });
}

void HarmonyHost::SurfaceDestroyed(uint64_t id)
{
    // Destroy GPU resources before ArkUI releases the corresponding surface.
    Invoke([this, id] {
        if (surfaceId_ == id)
        {
            ReleaseSurface();
            surfaceId_ = 0;
        }
        return true;
    });
}

void HarmonyHost::Touch(TouchEvent event)
{
    std::lock_guard lock(mutex_);
    if (!worker_.joinable() || stopping_)
        return;
    commands_.emplace_back([this, event] {
        if (foreground_ && surfaceReady_)
            dispatcher.OnTouch(event);
    });
    wake_.notify_one();
}

void HarmonyHost::RequestFrame()
{
    std::lock_guard lock(mutex_);
    if (!worker_.joinable() || stopping_ || framePending_)
        return;
    framePending_ = true;
    wake_.notify_one();
}

void HarmonyHost::ReleaseSurface()
{
    if (screen_.window_)
    {
        if (callbacks_.surfaceLost)
            callbacks_.surfaceLost();
        OH_NativeWindow_DestroyNativeWindow(screen_.window_);
        screen_.window_ = nullptr;
    }
    CPlatform::MainScreen = nullptr;
    surfaceReady_ = false;
    resetFrameTime_ = true;
}

void HarmonyHost::WorkerLoop()
{
    Config::Initialize();
    GLog->Initialize();
    RegisterEngineCVars();
    InitPlatform();
    Timer timer;
    bool stop = false;
    while (!stop)
    {
        std::deque<std::function<void()>> commands;
        bool frame = false;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || framePending_ || !commands_.empty(); });
            commands.swap(commands_);
            frame = std::exchange(framePending_, false);
            stop = stopping_;
        }
        for (auto& command : commands)
            command();
        if (!stop && frame && foreground_ && surfaceReady_ && callbacks_.frame &&
            screen_.GetSize().Width > 0 && screen_.GetSize().Height > 0)
        {
            if (std::exchange(resetFrameTime_, false))
                timer.Reset();
            callbacks_.frame(std::clamp(timer.GetElapsedTime(), 0.0f, 0.1f));
        }
    }
    ReleaseSurface();
    surfaceId_ = 0;
    foreground_ = false;
    Config::Finalize();
    GLog->Finalize();
}
}
