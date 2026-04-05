#include "Core/LogBackend.h"

#include <android/log.h>

namespace Aurora
{

void LogBackendOpen()
{
}

void LogBackendClose()
{
}

void LogBackendWrite(LogSeverity level, const char* messageUtf8)
{
    if (messageUtf8 == nullptr)
    {
        return;
    }

    int prio = ANDROID_LOG_INFO;
    switch (level)
    {
    case LogSeverity::Error:
        prio = ANDROID_LOG_ERROR;
        break;
    case LogSeverity::Warning:
        prio = ANDROID_LOG_WARN;
        break;
    case LogSeverity::Info:
    default:
        prio = ANDROID_LOG_INFO;
        break;
    }

    __android_log_print(prio, "GaEngine", "%s%s", LogSeverityPrefix(level), messageUtf8);
}

}  // namespace Aurora
