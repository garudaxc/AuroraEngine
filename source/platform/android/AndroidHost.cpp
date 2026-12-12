#include "AndroidHost.h"

#include "AndroidFileSystem.h"
#include "Core/CmdSystem.h"
#include "Core/Config.h"
#include "Core/Log.h"
#include "InputAndroid.h"
#include "tinygltf/json.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <string_view>
#include <utility>

namespace Aurora
{
namespace
{

String TrimWhitespace(std::string_view text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
    {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return String(text.substr(first, last - first + 1));
}

}  // namespace

AndroidMessageReply AndroidMessageReply::Ok(String jsonResult)
{
    AndroidMessageReply reply;
    reply.ok = true;
    reply.resultJson = jsonResult.empty() ? "{}" : std::move(jsonResult);
    return reply;
}

AndroidMessageReply AndroidMessageReply::Error(String code, String message)
{
    AndroidMessageReply reply;
    reply.ok = false;
    reply.errorCode = code.empty() ? "error" : std::move(code);
    reply.errorMessage = std::move(message);
    return reply;
}

String FormatAndroidMessageReplyJson(const AndroidMessageReply& reply)
{
    using nlohmann::json;
    if (reply.ok)
    {
        json resultVal = json::object();
        if (!reply.resultJson.empty())
        {
            json parsed = json::parse(reply.resultJson, nullptr, false);
            resultVal = parsed.is_discarded() ? json(reply.resultJson) : std::move(parsed);
        }
        return json{{"ok", true}, {"result", std::move(resultVal)}}
            .dump(-1, ' ', false, json::error_handler_t::replace);
    }

    return json{
        {"ok", false},
        {"error",
         {
             {"code", reply.errorCode.empty() ? "error" : reply.errorCode},
             {"message", reply.errorMessage},
         }},
    }
        .dump(-1, ' ', false, json::error_handler_t::replace);
}

CScreenAndroid::~CScreenAndroid()
{
    SetNativeWindow(nullptr);
}

void CScreenAndroid::SetNativeWindow(ANativeWindow* window)
{
    if (window == mWindow)
    {
        return;
    }
    if (mWindow != nullptr)
    {
        ANativeWindow_release(mWindow);
    }
    mWindow = window;
    if (mWindow != nullptr)
    {
        ANativeWindow_acquire(mWindow);
    }
}

void CScreenAndroid::SetDisplayMetrics(float density, int32 dpi)
{
    mDensity = density > 0.0f ? density : 1.0f;
    mDpi = dpi > 0 ? dpi : 160;
}

AndroidHost& AndroidHost::Instance()
{
    static AndroidHost s_instance;
    return s_instance;
}

AndroidHost::~AndroidHost()
{
    OnAppDestroy();
}

void AndroidHost::SetCallbacks(AndroidHostCallbacks callbacks)
{
    std::lock_guard<std::mutex> lock(mQueueMutex);
    mCallbacks = std::move(callbacks);
}

void AndroidHost::OnAppCreate(AAssetManager* assetManager,
                              const String& internalDataPath,
                              const String& cachePath,
                              float density,
                              int32 dpi)
{
    {
        std::lock_guard<std::mutex> lock(mQueueMutex);
        if (mWorkerRunning)
        {
            return;
        }
        mQueue.clear();
        mResumed = false;
        mSurfaceReady = false;
        mWorkerRunning = true;
    }

    SetAndroidAssetManager(assetManager);
    if (GPlatform != nullptr)
    {
        GPlatform->SetAppPaths(internalDataPath, cachePath);
    }
    mScreen.SetDisplayMetrics(density, dpi);

    auto startupFence = std::make_shared<std::promise<void>>();
    std::future<void> readyFuture = startupFence->get_future();
    mWorkerThread = std::thread(&AndroidHost::WorkerLoop, this, std::move(startupFence));
    readyFuture.wait();
}

void AndroidHost::OnAppDestroy()
{
    std::thread threadToJoin;
    {
        std::lock_guard<std::mutex> lock(mQueueMutex);
        if (!mWorkerRunning)
        {
            return;
        }
        Command cmd;
        cmd.type = CommandType::AppDestroy;
        mQueue.push_back(std::move(cmd));
        mQueueCond.notify_all();
        threadToJoin = std::move(mWorkerThread);
    }

    if (threadToJoin.joinable())
    {
        threadToJoin.join();
    }

    {
        std::lock_guard<std::mutex> lock(mQueueMutex);
        mWorkerRunning = false;
    }
}

void AndroidHost::OnResume()
{
    std::lock_guard<std::mutex> lock(mQueueMutex);
    if (!mWorkerRunning)
    {
        return;
    }
    Command cmd;
    cmd.type = CommandType::Resume;
    mQueue.push_back(std::move(cmd));
    mQueueCond.notify_one();
}

void AndroidHost::OnPause()
{
    std::lock_guard<std::mutex> lock(mQueueMutex);
    if (!mWorkerRunning)
    {
        return;
    }
    Command cmd;
    cmd.type = CommandType::Pause;
    mQueue.push_back(std::move(cmd));
    mQueueCond.notify_one();
}

void AndroidHost::OnSurfaceCreated(ANativeWindow* window)
{
    if (window == nullptr)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(mQueueMutex);
    if (!mWorkerRunning)
    {
        ANativeWindow_release(window);
        return;
    }

    Command cmd;
    cmd.type = CommandType::SurfaceCreated;
    cmd.window = window;
    mQueue.push_back(std::move(cmd));
    mQueueCond.notify_one();
}

void AndroidHost::OnSurfaceChanged(ANativeWindow* window, int width, int height)
{
    if (window == nullptr)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(mQueueMutex);
    if (!mWorkerRunning)
    {
        ANativeWindow_release(window);
        return;
    }

    Command cmd;
    cmd.type = CommandType::SurfaceChanged;
    cmd.window = window;
    cmd.width = width;
    cmd.height = height;
    mQueue.push_back(std::move(cmd));
    mQueueCond.notify_one();
}

void AndroidHost::OnSurfaceDestroyed()
{
    auto fence = std::make_shared<std::promise<void>>();
    std::future<void> future = fence->get_future();

    {
        std::lock_guard<std::mutex> lock(mQueueMutex);
        if (!mWorkerRunning)
        {
            return;
        }
        if (std::this_thread::get_id() == mWorkerThread.get_id())
        {
            TeardownSurface();
            return;
        }

        Command cmd;
        cmd.type = CommandType::SurfaceDestroyed;
        cmd.fence = fence;
        mQueue.push_back(std::move(cmd));
        mQueueCond.notify_all();
    }

    future.wait();
}

void AndroidHost::OnTouch(const TouchEvent& event)
{
    std::lock_guard<std::mutex> lock(mQueueMutex);
    if (!mWorkerRunning)
    {
        return;
    }
    Command cmd;
    cmd.type = CommandType::Touch;
    cmd.touch = event;
    mQueue.push_back(std::move(cmd));
    mQueueCond.notify_one();
}

void AndroidHost::OnKey(const KeyEvent& event)
{
    std::lock_guard<std::mutex> lock(mQueueMutex);
    if (!mWorkerRunning)
    {
        return;
    }
    Command cmd;
    cmd.type = CommandType::Key;
    cmd.key = event;
    mQueue.push_back(std::move(cmd));
    mQueueCond.notify_one();
}

AndroidMessageReply AndroidHost::SendMessage(const AndroidMessage& message, int timeoutMs)
{
    const int clampedTimeoutMs = std::clamp(timeoutMs, 100, 8000);
    std::shared_ptr<std::promise<AndroidMessageReply>> promise;
    std::future<AndroidMessageReply> future;

    {
        std::unique_lock<std::mutex> lock(mQueueMutex);
        if (!mWorkerRunning)
        {
            return AndroidMessageReply::Error("host_not_running", "AndroidHost worker is not running.");
        }
        if (std::this_thread::get_id() == mWorkerThread.get_id())
        {
            lock.unlock();
            return ProcessMessage(message);
        }

        promise = std::make_shared<std::promise<AndroidMessageReply>>();
        future = promise->get_future();

        Command cmd;
        cmd.type = CommandType::Message;
        cmd.message = message;
        cmd.messagePromise = promise;
        mQueue.push_back(std::move(cmd));
        mQueueCond.notify_one();
    }

    if (future.wait_for(std::chrono::milliseconds(clampedTimeoutMs)) == std::future_status::ready)
    {
        return future.get();
    }

    return AndroidMessageReply::Error("timeout", "Timed out waiting for AndroidHost worker thread.");
}

void AndroidHost::TeardownSurface()
{
    if (mSurfaceReady)
    {
        mSurfaceReady = false;
        if (mCallbacks.onSurfaceDestroyed)
        {
            mCallbacks.onSurfaceDestroyed(&mScreen);
        }
    }
    mScreen.SetNativeWindow(nullptr);
    CPlatform::MainScreen = nullptr;
}

void AndroidHost::DrainAndReleasePendingCommands()
{
    std::deque<Command> leftover;
    {
        std::lock_guard<std::mutex> lock(mQueueMutex);
        leftover.swap(mQueue);
    }

    for (auto& cmd : leftover)
    {
        if (cmd.window != nullptr)
        {
            ANativeWindow_release(cmd.window);
            cmd.window = nullptr;
        }
        if (cmd.fence)
        {
            cmd.fence->set_value();
        }
        if (cmd.messagePromise)
        {
            cmd.messagePromise->set_value(
                AndroidMessageReply::Error("app_stopping", "AndroidHost is shutting down."));
        }
    }
}

AndroidMessageReply AndroidHost::ProcessMessage(const AndroidMessage& rawMessage)
{
    using nlohmann::json;

    AndroidMessage resolved = rawMessage;
    resolved.command = TrimWhitespace(resolved.command);

    if (resolved.command.empty() && !resolved.payload.empty())
    {
        const json envelope = json::parse(resolved.payload, nullptr, false);
        if (envelope.is_object())
        {
            const auto cmdIt = envelope.find("command");
            if (cmdIt != envelope.end() && cmdIt->is_string())
            {
                resolved.command = TrimWhitespace(cmdIt->get_ref<const std::string&>());
                const auto paramsIt = envelope.find("params");
                if (paramsIt != envelope.end())
                {
                    resolved.payload = paramsIt->dump(-1, ' ', false, json::error_handler_t::replace);
                }
                else
                {
                    resolved.payload.clear();
                }
            }
        }
    }

    if (resolved.command.empty())
    {
        return AndroidMessageReply::Error(
            "invalid_request",
            "Missing command. Pass --es cmd <command>, --es console <line>, or JSON {\"command\":\"...\"}.");
    }

    if (GLog != nullptr)
    {
        String loggedPayload = resolved.payload;
        if (loggedPayload.size() > 512)
        {
            loggedPayload.resize(512);
            loggedPayload += "...";
        }
        GLog->Info("AndroidHost: ADB message command='%s' payload='%s'",
                   resolved.command.c_str(),
                   loggedPayload.c_str());
    }

    std::function<bool(const AndroidMessage&, AndroidMessageReply&)> appHandler;
    {
        std::lock_guard<std::mutex> lock(mQueueMutex);
        appHandler = mCallbacks.onMessage;
    }

    if (appHandler)
    {
        AndroidMessageReply appReply;
        try
        {
            if (appHandler(resolved, appReply))
            {
                return appReply;
            }
        }
        catch (const std::exception& error)
        {
            return AndroidMessageReply::Error("handler_exception", error.what());
        }
    }

    if (resolved.command == "ping")
    {
        const json result{
            {"pong", true},
            {"resumed", mResumed},
            {"surface_ready", mSurfaceReady},
            {"width", mScreen.GetSize().Width},
            {"height", mScreen.GetSize().Height},
            {"dpi", mScreen.GetDpi()},
            {"density", mScreen.GetDensity()},
        };
        return AndroidMessageReply::Ok(result.dump(-1, ' ', false, json::error_handler_t::replace));
    }

    if (resolved.command == "console" || resolved.command == "cmd")
    {
        String line = resolved.payload;
        const json parsed = json::parse(resolved.payload, nullptr, false);
        if (parsed.is_object())
        {
            for (const char* key : {"line", "cmd", "command"})
            {
                const auto it = parsed.find(key);
                if (it != parsed.end() && it->is_string())
                {
                    line = it->get<String>();
                    break;
                }
            }
        }

        const String trimmedLine = TrimWhitespace(line);
        if (trimmedLine.empty())
        {
            return AndroidMessageReply::Error("invalid_request", "Expected a non-empty console command line.");
        }

        const CommandResult res = GetCommandSystem().ExecuteConsoleLine(trimmedLine);
        if (GLog != nullptr)
        {
            for (const auto& outLine : res.lines)
            {
                if (res.success)
                {
                    GLog->Info("[console] %s", outLine.c_str());
                }
                else
                {
                    GLog->Warning("[console] %s", outLine.c_str());
                }
            }
        }

        if (res.success)
        {
            const json result{
                {"command", trimmedLine},
                {"lines", res.lines},
            };
            return AndroidMessageReply::Ok(result.dump(-1, ' ', false, json::error_handler_t::replace));
        }

        String errorMsg;
        for (size_t i = 0; i < res.lines.size(); ++i)
        {
            if (i > 0)
            {
                errorMsg += '\n';
            }
            errorMsg += res.lines[i];
        }
        if (errorMsg.empty())
        {
            errorMsg = "Console command failed.";
        }
        return AndroidMessageReply::Error("console_error", errorMsg);
    }

    if (resolved.command == "help")
    {
        const json result{
            {"engine_commands", {"ping", "console", "cmd", "help"}},
            {"usage", "Send --es cmd <command> [--es payload <json>] or --es console \"<line>\"."},
        };
        return AndroidMessageReply::Ok(result.dump(-1, ' ', false, json::error_handler_t::replace));
    }

    return AndroidMessageReply::Error(
        "unknown_command",
        "Unknown ADB command '" + resolved.command + "'. Try 'help', 'ping', or 'console'.");
}

void AndroidHost::HandleCommand(Command& cmd, bool& outQuit)
{
    switch (cmd.type)
    {
    case CommandType::Resume:
        mResumed = true;
        mTimer.Start();
        if (GLog != nullptr)
        {
            GLog->Info("AndroidHost: OnResume");
        }
        break;

    case CommandType::Pause:
        mResumed = false;
        mTimer.Stop();
        if (GLog != nullptr)
        {
            GLog->Info("AndroidHost: OnPause");
        }
        break;

    case CommandType::SurfaceCreated:
    {
        TeardownSurface();

        if (cmd.window != nullptr)
        {
            mScreen.SetNativeWindow(cmd.window);
            const int w = ANativeWindow_getWidth(cmd.window);
            const int h = ANativeWindow_getHeight(cmd.window);
            mScreen.mScreenSize = RectSize(w, h);
            CPlatform::MainScreen = &mScreen;

            bool ok = true;
            if (mCallbacks.onSurfaceCreated)
            {
                ok = mCallbacks.onSurfaceCreated(&mScreen, cmd.window);
            }
            else
            {
                ANativeWindow_release(cmd.window);
            }
            cmd.window = nullptr;

            if (ok)
            {
                mSurfaceReady = true;
                mTimer.Reset();
            }
            else
            {
                mSurfaceReady = false;
                mScreen.SetNativeWindow(nullptr);
                CPlatform::MainScreen = nullptr;
            }
        }
        break;
    }

    case CommandType::SurfaceChanged:
        if (cmd.window != nullptr)
        {
            if (mSurfaceReady)
            {
                mScreen.SetNativeWindow(cmd.window);
                mScreen.mScreenSize = RectSize(cmd.width, cmd.height);
                if (mCallbacks.onSurfaceChanged)
                {
                    mCallbacks.onSurfaceChanged(&mScreen, cmd.window, cmd.width, cmd.height);
                }
                else
                {
                    ANativeWindow_release(cmd.window);
                }
            }
            else
            {
                ANativeWindow_release(cmd.window);
            }
            cmd.window = nullptr;
        }
        break;

    case CommandType::SurfaceDestroyed:
        TeardownSurface();
        if (cmd.fence)
        {
            cmd.fence->set_value();
        }
        break;

    case CommandType::Touch:
        DispatchAndroidTouchEvent(cmd.touch);
        break;

    case CommandType::Key:
        DispatchAndroidKeyEvent(cmd.key);
        break;

    case CommandType::Message:
    {
        AndroidMessageReply reply = ProcessMessage(cmd.message);
        if (cmd.messagePromise)
        {
            cmd.messagePromise->set_value(std::move(reply));
        }
        break;
    }

    case CommandType::AppDestroy:
        outQuit = true;
        break;
    }
}

void AndroidHost::WorkerLoop(std::shared_ptr<std::promise<void>> startupFence)
{
    if (!mCoreStarted)
    {
        Config::Initialize();
        GLog->Initialize();
        RegisterEngineCVars();
        InitPlatform();
        GLog->Info("AndroidHost worker started (dpi=%d, density=%.2f)", mScreen.GetDpi(), mScreen.GetDensity());
        mCoreStarted = true;
    }
    mTimer.Reset();
    startupFence->set_value();

    bool quit = false;
    while (!quit)
    {
        std::deque<Command> batch;
        {
            std::unique_lock<std::mutex> lock(mQueueMutex);
            if (!mResumed || !mSurfaceReady)
            {
                mQueueCond.wait(lock, [this]() {
                    return !mQueue.empty() || (mResumed && mSurfaceReady);
                });
            }
            batch.swap(mQueue);
        }

        for (auto& cmd : batch)
        {
            HandleCommand(cmd, quit);
            if (quit)
            {
                break;
            }
        }

        if (quit)
        {
            break;
        }

        if (mResumed && mSurfaceReady)
        {
            const float dt = std::clamp(mTimer.GetElapsedTime(), 0.0f, 0.1f);
            if (mCallbacks.onFrame)
            {
                mCallbacks.onFrame(dt);
            }
        }
    }

    TeardownSurface();
    DrainAndReleasePendingCommands();

    if (mCoreStarted)
    {
        GLog->Info("AndroidHost worker shutting down");
        Config::Finalize();
        GLog->Finalize();
        mCoreStarted = false;
    }
}

}  // namespace Aurora
