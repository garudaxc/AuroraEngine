#include "Core/stdheader.h"
#include <time.h>
#include "Core/Application.h"
#if defined(_WIN32)
#include <Windows.h>
#include "Core/Console.h"
#endif
#if defined(__ANDROID__)
#include "Core/Log.h"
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
        return RendererType::DirectX11;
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
#if defined(_WIN32)
            Console::AppendText(ss.str().c_str());
#elif defined(__ANDROID__)
            if (GLog != nullptr)
            {
                GLog->Info("%s", ss.str().c_str());
            }
#endif
        }

        return elepsed;
    }

#if defined(_WIN32)
    extern void EngineWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
#endif
}
