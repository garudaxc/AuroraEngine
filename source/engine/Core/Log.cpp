#include "Core/stdheader.h"
#include "Core/Log.h"
#include "Core/LogBackend.h"
#include "Core/LogFormat.h"

#include <cstdarg>
#include <string>

namespace Aurora
{

static Log gLog;
Log* GLog = &gLog;

Log::Log(void) = default;

Log::~Log(void) = default;

void Log::Initialize()
{
    std::lock_guard<std::mutex> lock(mutex_);
    LogBackendOpen();
}

void Log::Finalize()
{
    std::lock_guard<std::mutex> lock(mutex_);
    LogBackendClose();
}

void Log::WriteFormatted(LogSeverity severity, const char* text, va_list args)
{
    if (text == nullptr)
    {
        return;
    }

    char stackBuffer[512];
    va_list argsCopy;
    va_copy(argsCopy, args);
    const int required = LogFormatVsnprintf(stackBuffer, sizeof(stackBuffer), text, args);

    std::string dynamicBuffer;
    const char* message = stackBuffer;
    if (required >= static_cast<int>(sizeof(stackBuffer)))
    {
        dynamicBuffer.resize(static_cast<size_t>(required) + 1);
        LogFormatVsnprintf(dynamicBuffer.data(), dynamicBuffer.size(), text, argsCopy);
        message = dynamicBuffer.c_str();
    }
    va_end(argsCopy);

    std::lock_guard<std::mutex> lock(mutex_);
    LogBackendWrite(severity, message);
}

void Log::Error(const char* text, ...)
{
    va_list argptr;
    va_start(argptr, text);
    WriteFormatted(LogSeverity::Error, text, argptr);
    va_end(argptr);
}

void Log::Warning(const char* text, ...)
{
    va_list argptr;
    va_start(argptr, text);
    WriteFormatted(LogSeverity::Warning, text, argptr);
    va_end(argptr);
}

void Log::Info(const char* text, ...)
{
    va_list argptr;
    va_start(argptr, text);
    WriteFormatted(LogSeverity::Info, text, argptr);
    va_end(argptr);
}

}  // namespace Aurora
