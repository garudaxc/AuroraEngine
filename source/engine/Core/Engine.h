#pragma once
#include "Core/stdheader.h"
#include "Render/RHI/Renderer.h"
#include <memory>
#include <optional>

namespace Aurora
{

    class Engine;
    class IRenderDevice;
    class Timer;
    class ResourceManager;
    class CScreen;

    Engine* GetEngine();

    class Engine
    {
    public:
        static Engine* Create();

        ~Engine();
        bool Init(CScreen* InScreen, std::optional<RendererType> rendererOverride = {});
        void Destroy();

        IRenderDevice* GetRenderer();
        Timer* GetTimer();
        ResourceManager* GetResourceManager();

        void ResetDevice();
        void LostDevice();

        bool RenderOneFrame(float elapsedTime);
        bool ResizeFrameBuffer(uint width, uint height);
        int IssuePickupTest(int x, int y, int windowSize);

        float GetFPS() const;

        String mCommandLine;

    private:
        Engine();
        std::optional<RendererType> ParseRendererOverride(const String& cmd);

        std::unique_ptr<Timer> m_pTimer;
        std::unique_ptr<ResourceManager> m_pResourceManager;

        float m_fps;
        float mFrameTime = 0.0f;
        uint mFrameCount = 0;
        bool mPlatformInitialized = false;

    };

    inline IRenderDevice* Engine::GetRenderer()
    {
        // A device recreation can replace the renderer while the engine is alive.
        return GRenderDevice;
    }

    inline Timer* Engine::GetTimer()
    {
        return m_pTimer.get();
    }

    inline ResourceManager* Engine::GetResourceManager()
    {
        return m_pResourceManager.get();
    }

    inline float Engine::GetFPS() const
    {
        return m_fps;
    }



}
