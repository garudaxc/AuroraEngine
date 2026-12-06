#pragma once
#include "Core/stdheader.h"
#include "Render/Renderer.h"
#include <memory>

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
        bool Init(CScreen* InScreen);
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

        void ParseCommandLine(const String& cmd);

        String mCommandLine;

    private:
        Engine();

        IRenderDevice* m_pRenderer;
        std::unique_ptr<Timer> m_pTimer;
        std::unique_ptr<ResourceManager> m_pResourceManager;

        float m_fps;
        float mFrameTime = 0.0f;
        uint mFrameCount = 0;
        bool mPlatformInitialized = false;

        RendererType mRendererType = DirectX11;
        bool mRendererTypeFromCommandLine = false;

    };

    inline IRenderDevice* Engine::GetRenderer()
    {
        return m_pRenderer;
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
