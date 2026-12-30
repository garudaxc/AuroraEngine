#include "HarmonyHost.h"
#include "HarmonyPlatform.h"
#include "MobileAgentSocket.h"

#include "Core/AgentServer.h"
#include "Core/CheckpointRegistry.h"
#include "Core/CmdSystem.h"
#include "Core/Config.h"
#include "Core/InspectHub.h"
#include "Core/Log.h"
#include "Core/SimulationControl.h"
#include "Core/Timer.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/RHI/Renderer.h"
#include "Scene/InputInjector.h"
#include "tinygltf/json.hpp"

#include <native_window/external_window.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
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

std::string ToLowerAscii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

} // namespace

EventDispatcher* GEventDisPatcher = &dispatcher;

HarmonyHost::HarmonyHost() = default;
HarmonyHost::~HarmonyHost() { Stop(); }

bool HarmonyHost::Start(NativeResourceManager* resources, const std::string& files, const std::string& cache,
    HarmonyHostCallbacks callbacks, const std::string& agentMode, const std::string& agentSocket)
{
    if (worker_.joinable() || !resources || files.empty() || cache.empty())
        return false;
    stopping_ = false;
    framePending_ = false;
    files_ = files;
    cache_ = cache;
    agentMode_ = agentMode.empty() ? "dev" : agentMode;
    agentSocketSpec_ = agentSocket;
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
    if (agentSocket_)
    {
        agentSocket_->SignalStop();
    }

    {
        std::lock_guard lock(mutex_);
        if (!worker_.joinable())
        {
            if (agentSocket_)
            {
                agentSocket_->Join();
                agentSocket_.reset();
            }
            return;
        }
        stopping_ = true;
    }
    wake_.notify_all();
    worker_.join();

    if (agentSocket_)
    {
        agentSocket_->Join();
        agentSocket_.reset();
    }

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
        HostCommand cmd;
        cmd.run = [completion, callback = std::move(callback)] {
            try
            {
                completion->set_value(callback());
            }
            catch (const std::exception& error)
            {
                GLog->Error("HarmonyOS host command failed: %s", error.what());
                completion->set_value(false);
            }
        };
        commands_.push_back(std::move(cmd));
    }
    wake_.notify_one();
    return result.get();
}

std::string HarmonyHost::DispatchAgentRequestJson(const std::string& requestJson, int timeoutMs)
{
    const int clampedTimeoutMs = std::clamp(timeoutMs, 100, 60000);
    auto promise = std::make_shared<std::promise<std::string>>();
    auto future = promise->get_future();
    {
        std::lock_guard lock(mutex_);
        if (!worker_.joinable() || stopping_)
            return R"({"ok":false,"error":{"code":"app_stopping","message":"HarmonyHost is shutting down."}})";
        if (std::this_thread::get_id() == worker_.get_id())
            return ProcessAgentRequestJson(requestJson);

        HostCommand cmd;
        cmd.agentPromise = promise;
        cmd.run = [this, promise, requestJson] {
            try
            {
                promise->set_value(ProcessAgentRequestJson(requestJson));
            }
            catch (const std::exception& error)
            {
                nlohmann::json err{
                    {"ok", false},
                    {"error", {{"code", "internal_error"}, {"message", error.what()}}},
                };
                promise->set_value(err.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
            }
        };
        commands_.push_back(std::move(cmd));
    }
    wake_.notify_one();

    if (future.wait_for(std::chrono::milliseconds(clampedTimeoutMs)) == std::future_status::ready)
        return future.get();
    return R"({"ok":false,"error":{"code":"timeout","message":"Timed out waiting for HarmonyHost worker thread."}})";
}

std::string HarmonyHost::ProcessAgentRequestJson(const std::string& requestJson)
{
    using nlohmann::json;
#if defined(GA_ENABLE_AGENT_RUNTIME) && GA_ENABLE_AGENT_RUNTIME
    const json envelope = json::parse(requestJson, nullptr, false);
    if (envelope.is_discarded() || !envelope.is_object())
        return R"({"ok":false,"error":{"code":"invalid_json","message":"Request must be a JSON object."}})";
    const json response = GetAgentServer().DispatchEnvelope(envelope);
    return response.dump(-1, ' ', false, json::error_handler_t::replace);
#else
    (void)requestJson;
    return R"({"ok":false,"error":{"code":"unavailable","message":"Agent runtime is disabled in this build."}})";
#endif
}

void HarmonyHost::ExecuteSingleFrame(float dt)
{
    InputInjector::Get().TickFrame(GEventDisPatcher);
    if (callbacks_.frame)
        callbacks_.frame(dt);
    SimulationControl::Get().RecordAdvancedFrame(dt);
}

void HarmonyHost::DrainPendingCommands()
{
    std::deque<HostCommand> leftover;
    {
        std::lock_guard lock(mutex_);
        leftover.swap(commands_);
    }
    for (auto& cmd : leftover)
    {
        if (cmd.agentPromise)
        {
            cmd.agentPromise->set_value(
                R"({"ok":false,"error":{"code":"app_stopping","message":"HarmonyHost is shutting down."}})");
        }
    }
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
        density_ = density > 0.0f ? density : 1.0f;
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
        surfaceReady_ = callbacks_.surfaceReady && callbacks_.surfaceReady(&screen_, density_);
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
    HostCommand cmd;
    cmd.run = [this, event] {
        if (foreground_ && surfaceReady_)
            dispatcher.OnTouch(event);
    };
    commands_.push_back(std::move(cmd));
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
    GLog->Info("HarmonyHost worker started (agent_mode=%s, agent_socket=%s)",
               agentMode_.c_str(), agentSocketSpec_.c_str());

    ScopedInspectNode engineInspect;
    ScopedInspectNode simInspect;
    ScopedCheckpointProvider simCheckpoint;

#if defined(GA_ENABLE_AGENT_RUNTIME) && GA_ENABLE_AGENT_RUNTIME
    const std::string modeLower = ToLowerAscii(agentMode_);
    AgentServer& agentServer = GetAgentServer();
    agentServer.SetMode(modeLower == "readonly" ? AgentMode::ReadOnly : AgentMode::Dev);

    const std::filesystem::path agentOutputDir = cache_.empty()
        ? std::filesystem::path{}
        : (std::filesystem::u8path(cache_) / "agent_out");

    auto buildHostInfo = [this, agentOutputDir]() -> nlohmann::json {
        uint width = static_cast<uint>(std::max(0, screen_.GetSize().Width));
        uint height = static_cast<uint>(std::max(0, screen_.GetSize().Height));
        if (GRenderDevice)
            GRenderDevice->GetFrameBufferSize(width, height);
        return nlohmann::json{
            {"platform", "harmonyos"},
            {"renderer", "vulkan"},
            {"width", width},
            {"height", height},
            {"density", density_},
            {"foreground", foreground_},
            {"surface_ready", surfaceReady_},
            {"headless", false},
            {"device_generation", GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0},
            {"agent_socket", agentSocketSpec_},
            {"agent_endpoint", agentSocket_ ? agentSocket_->Endpoint() : std::string{}},
            {"agent_output_dir", agentOutputDir.u8string()},
            {"internal_data_path", files_},
            {"cache_path", cache_},
        };
    };

    AgentHostHooks hooks;
    hooks.stepOneFrame = [this](float dt) -> bool {
        if (!surfaceReady_ || screen_.GetSize().Width <= 0 || screen_.GetSize().Height <= 0)
            return false;
        ExecuteSingleFrame(dt);
        return true;
    };
    hooks.captureFrame = [this](FramePixels& outPixels, bool includeUi, std::string& error) -> bool {
        if (!surfaceReady_ || !callbacks_.captureFrame)
        {
            error = "HarmonyOS renderer surface is not ready for frame capture.";
            return false;
        }
        return callbacks_.captureFrame(outPixels, includeUi, error);
    };
    hooks.savePng = [](FramePixels& pixels, const std::filesystem::path& output, std::string& error) -> bool {
        return SaveFramePixelsPng(pixels, output, error);
    };
    hooks.defaultOutputDir = agentOutputDir;
    hooks.requestQuit = [this]() {
        if (callbacks_.requestQuit)
            callbacks_.requestQuit();
    };
    hooks.queryHostInfo = buildHostInfo;
    hooks.queryViewportSize = [this]() -> std::pair<int, int> {
        uint width = static_cast<uint>(std::max(0, screen_.GetSize().Width));
        uint height = static_cast<uint>(std::max(0, screen_.GetSize().Height));
        if (GRenderDevice)
            GRenderDevice->GetFrameBufferSize(width, height);
        return {static_cast<int>(width), static_cast<int>(height)};
    };
    hooks.renderDiagnosticFrame = [this](std::string& error) -> bool {
        if (!surfaceReady_ || !callbacks_.renderDiagnosticFrame)
        {
            error = "HarmonyOS renderer surface is not ready for diagnostic frame rendering.";
            return false;
        }
        return callbacks_.renderDiagnosticFrame(error);
    };
    hooks.eventDispatcher = GEventDisPatcher;
    agentServer.SetHostHooks(std::move(hooks));

    engineInspect = ScopedInspectNode(InspectHub::Get(), "engine",
        "Engine runtime and active HarmonyOS Vulkan render device info.",
        [buildHostInfo](AgentDetailLevel) -> nlohmann::json { return buildHostInfo(); });

    simInspect = ScopedInspectNode(InspectHub::Get(), "simulation",
        "Simulation clock, frame index, and seed.",
        [](AgentDetailLevel) -> nlohmann::json {
            const auto snap = SimulationControl::Get().Snapshot();
            return nlohmann::json{
                {"mode", snap.mode == SimulationMode::Paused ? "paused" : "realtime"},
                {"frame_index", snap.frameIndex},
                {"total_sim_time", snap.totalSimTime},
                {"fixed_dt", snap.fixedDt},
                {"time_scale", snap.timeScale},
                {"random_seed", snap.randomSeed},
            };
        });

    simCheckpoint = ScopedCheckpointProvider(CheckpointRegistry::Get(), "simulation",
        CheckpointProvider{
            []() -> nlohmann::json {
                const auto snap = SimulationControl::Get().Snapshot();
                return nlohmann::json{
                    {"paused", snap.mode == SimulationMode::Paused},
                    {"fixed_dt", snap.fixedDt},
                    {"time_scale", snap.timeScale},
                    {"random_seed", snap.randomSeed},
                };
            },
            [](const nlohmann::json& data, std::string& error) -> bool {
                if (!data.is_object())
                {
                    error = "Expected object for simulation checkpoint.";
                    return false;
                }
                SimulationControl& sim = SimulationControl::Get();
                if (data.value("paused", false))
                    sim.Pause();
                else
                    sim.Resume();
                sim.SetFixedDt(data.value("fixed_dt", 0.0f));
                sim.SetTimeScale(data.value("time_scale", 1.0f));
                sim.SetRandomSeed(data.value("random_seed", 0u));
                return true;
            },
        });
#endif

    if (callbacks_.coreStarted)
        callbacks_.coreStarted();

#if defined(GA_ENABLE_AGENT_RUNTIME) && GA_ENABLE_AGENT_RUNTIME
    if (!agentSocketSpec_.empty())
    {
        agentSocket_ = std::make_unique<MobileAgentSocketServer>();
        agentSocket_->Start(agentSocketSpec_, [this](const std::string& line) -> std::string {
            return DispatchAgentRequestJson(line, 30000);
        });
    }
#endif

    Timer timer;
    bool stop = false;
    while (!stop)
    {
        std::deque<HostCommand> commands;
        bool frame = false;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || framePending_ || !commands_.empty(); });
            commands.swap(commands_);
            frame = std::exchange(framePending_, false);
            stop = stopping_;
        }
        for (auto& command : commands)
        {
            if (stop && command.agentPromise)
            {
                command.agentPromise->set_value(
                    R"({"ok":false,"error":{"code":"app_stopping","message":"HarmonyHost is shutting down."}})");
                continue;
            }
            if (command.run)
                command.run();
        }
        if (!stop && frame && foreground_ && surfaceReady_ && callbacks_.frame &&
            screen_.GetSize().Width > 0 && screen_.GetSize().Height > 0 &&
            !SimulationControl::Get().IsPaused())
        {
            if (std::exchange(resetFrameTime_, false))
                timer.Reset();
            const float rawDt = std::clamp(timer.GetElapsedTime(), 0.0f, 0.1f);
            float dt = rawDt;
            if (SimulationControl::Get().TryAdvanceRealtimeFrame(rawDt, dt))
                ExecuteSingleFrame(dt);
        }
    }

    if (agentSocket_)
        agentSocket_->SignalStop();

    ReleaseSurface();
    DrainPendingCommands();

    if (callbacks_.coreStopping)
        callbacks_.coreStopping();

#if defined(GA_ENABLE_AGENT_RUNTIME) && GA_ENABLE_AGENT_RUNTIME
    InputInjector::Get().Reset(GEventDisPatcher);
    GetAgentServer().ClearHostHooks();
#endif

    surfaceId_ = 0;
    foreground_ = false;
    GLog->Info("HarmonyHost worker shutting down");
    Config::Finalize();
    GLog->Finalize();
}

} // namespace Aurora
