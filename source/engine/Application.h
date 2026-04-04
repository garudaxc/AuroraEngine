#ifndef GAAPPLICATION_H
#define GAAPPLICATION_H

#include "stdheader.h"
#include "Timer.h"
#include "Pipeline.h"
#include "Engine.h"

namespace Aurora
{

    
    class Application
    {
    public:

        static Application* GetCurrentApplication();
        void SwitchApplication();

        
        Application(const string& Name);
        virtual ~Application();


        virtual bool OnInitApp() = 0;

        virtual void OnResizeFrameBuffer(int width, int height)
        {
        }

        virtual void OnUpdate(float dt)
        {
        }

        virtual void OnRender()
        {
        }

        // 当命令行未带 -renderer 时，Engine::Init 使用此值选择图形后端；子类可 override 修改默认。
        virtual RendererType GetPreferredRendererType() const { return RendererType::DirectX11; }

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
