#include "Core/LogBackend.h"

#include <fstream>
#include <windows.h>

namespace Aurora
{

namespace
{
std::ofstream g_logFile;
}

void LogBackendOpen()
{
    g_logFile.open("GaEngine.log", std::ios_base::out | std::ios_base::trunc);
}

void LogBackendClose()
{
    if (g_logFile.is_open())
    {
        g_logFile.close();
    }
}

void LogBackendWrite(LogSeverity level, const char* messageUtf8)
{
    if (messageUtf8 == nullptr)
    {
        return;
    }
    if (g_logFile.is_open())
    {
        g_logFile << LogSeverityPrefix(level) << messageUtf8 << std::endl;
    }
    else
    {
        OutputDebugStringA(LogSeverityPrefix(level));
        OutputDebugStringA(messageUtf8);
        OutputDebugStringA("\n");
    }
}

}  // namespace Aurora
