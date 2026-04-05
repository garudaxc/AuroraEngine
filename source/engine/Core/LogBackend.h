#pragma once

#include <cstdint>

namespace Aurora
{

enum class LogSeverity : std::int8_t
{
    Error,
    Warning,
    Info,
};

inline const char* LogSeverityPrefix(LogSeverity level)
{
    switch (level)
    {
    case LogSeverity::Error:
        return "Error : ";
    case LogSeverity::Warning:
        return "Warning : ";
    case LogSeverity::Info:
        return "Info : ";
    default:
        return "";
    }
}

void LogBackendOpen();
void LogBackendClose();
void LogBackendWrite(LogSeverity level, const char* messageUtf8);

}  // namespace Aurora
