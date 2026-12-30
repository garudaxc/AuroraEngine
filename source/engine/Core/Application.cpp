#include "Core/stdheader.h"
#include <time.h>
#include "Core/Application.h"
#include "Core/Console.h"
#include "Render/RHI/Renderer.h"
#if defined(_WIN32)
#include <Windows.h>
#endif

namespace Aurora
{

    Application*   GApplications;


    Application* Application::GetCurrentApplication()
    {
        return GApplications;
    }

    void Application::SwitchApplication()
    {
    }

    Application::Application(const string& Name)
    {
        mName = Name;
        mNextApplication = GApplications;
        GApplications = this;
    }


    Application::~Application()
    {
    }

    RendererType Application::GetPreferredRendererType() const
    {
        return IRenderDevice::GetDefaultType();
    }

    void Application::StartTiming()
    {
        TimeStart = clock();
    }

    float Application::EndTiming(char* text, bool bTextout)
    {
        TimeEnd = clock();

        float elepsed = (TimeEnd - TimeStart) / (float)CLOCKS_PER_SEC;
        if (bTextout)
        {
            std::stringstream ss;
            ss << text << " : " << elepsed << std::endl;
            Console::AppendText(ss.str().c_str());
        }

        return elepsed;
    }

#if defined(_WIN32)
    extern void EngineWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
#endif
}
