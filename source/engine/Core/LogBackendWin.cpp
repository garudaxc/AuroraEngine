#include "Core/LogBackend.h"

#include <cassert>
#include <fstream>

namespace Aurora
{

namespace
{
std::ofstream g_logFile;
}

void LogBackendOpen()
{
    g_logFile.open("GaEngine.log", std::ios_base::out | std::ios_base::trunc);
    assert(g_logFile.is_open());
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
    if (!g_logFile.is_open() || messageUtf8 == nullptr)
    {
        return;
    }
    g_logFile << LogSeverityPrefix(level) << messageUtf8 << std::endl << std::flush;
}

}  // namespace Aurora
