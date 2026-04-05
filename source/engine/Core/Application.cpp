#include "stdheader.h"
#include <time.h>
#include "Application.h"
#if defined(_WIN32)
#include "Console.h"
#endif
#if defined(__ANDROID__)
#include "Log.h"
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
