#ifndef GAAPPLICATION_H
#define GAAPPLICATION_H

#include "Core/stdheader.h"
#include "Core/Engine.h"

namespace Aurora
{

    
    class Application
    {
    public:

        static Application* GetCurrentApplication();
        void SwitchApplication();

        
        Application(const string& Name);
        virtual ~Application();


        // Called on Windows before the window and renderer are created.
        virtual void OnConfigureStartup() {}
        virtual bool OnInitApp() = 0;
        // Also called after a failed OnInitApp, while the render device is still available.
        virtual void OnShutdownApp() {}

        virtual void OnResizeFrameBuffer(int /*width*/, int /*height*/)
        {
        }

        virtual void OnUpdate(float /*dt*/)
        {
        }

        virtual void OnRender()
        {
        }

        // A loading frame submits rendering work without advancing the game clock.
        virtual bool NeedsResourceFrame() const { return false; }
        virtual void OnResourceFrame() {}

        virtual RendererType GetPreferredRendererType() const;

        void StartTiming();
        float EndTiming(char* text, bool bTextout = true);

    protected:
        string mName;


        long TimeStart;
        long TimeEnd;

        Application*    mNextApplication = nullptr;

    private:
    };
}


#endif
