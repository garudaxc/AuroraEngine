#include "AndroidHost.h"

#include "AndroidFileSystem.h"
#include "Core/CmdSystem.h"
#include "Core/Config.h"
#include "Core/Log.h"
#include "InputAndroid.h"

#include <algorithm>
#include <utility>

namespace Aurora
{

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
    }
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
