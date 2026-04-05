#include "Core/stdheader.h"
#include "Core/Log.h"
#include "Core/LogBackend.h"
#include "Core/LogFormat.h"
#include "System/Platform.h"

#include <cstdarg>

namespace Aurora
{

static Log gLog;
Log* GLog = &gLog;

Log::Log(void)
{
}

Log::~Log(void)
{
}

void Log::Initialize()
{
    m_pLock = CreateThreadLock();
    LogBackendOpen();
}

void Log::Finalize()
{
    LogBackendClose();

    m_pLock->Release();
    m_pLock = nullptr;
}

void Log::Error(const char* text, ...)
{
    LockObject lock(m_pLock);

    va_list argptr;
    va_start(argptr, text);
    LogFormatVsnprintf(m_TextBuffer, sizeof(m_TextBuffer), text, argptr);
    va_end(argptr);

    LogBackendWrite(LogSeverity::Error, m_TextBuffer);
}

void Log::Warning(const char* text, ...)
{
    LockObject lock(m_pLock);

    va_list argptr;
    va_start(argptr, text);
    LogFormatVsnprintf(m_TextBuffer, sizeof(m_TextBuffer), text, argptr);
    va_end(argptr);

    LogBackendWrite(LogSeverity::Warning, m_TextBuffer);
}

void Log::Info(const char* text, ...)
{
    LockObject lock(m_pLock);

    va_list argptr;
    va_start(argptr, text);
    LogFormatVsnprintf(m_TextBuffer, sizeof(m_TextBuffer), text, argptr);
    va_end(argptr);

    LogBackendWrite(LogSeverity::Info, m_TextBuffer);
}

}  // namespace Aurora
