#include "Core/stdheader.h"
#include "Core/Log.h"
#include "Core/LogBackend.h"
#include "Core/LogFormat.h"

#include <chrono>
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

void Log::SetCurrentFrame(std::uint64_t frame)
{
    currentFrame_.store(frame, std::memory_order_relaxed);
}

std::uint64_t Log::LatestSeq() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return nextSeq_;
}

std::vector<LogEntry> Log::QueryLogs(std::uint64_t sinceSeq, LogSeverity minSeverity, std::size_t limit,
    bool* truncated) const
{
    if (truncated)
        *truncated = false;

    std::vector<LogEntry> results;
    if (limit == 0)
        return results;

    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& entry : history_)
    {
        if (entry.seq <= sinceSeq)
            continue;
        if (static_cast<int>(entry.severity) > static_cast<int>(minSeverity))
            continue;
        if (results.size() >= limit)
        {
            if (truncated)
                *truncated = true;
            break;
        }
        results.push_back(entry);
    }
    return results;
}

void Log::ClearHistory()
{
    std::lock_guard<std::mutex> lock(mutex_);
    history_.clear();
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

    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    std::lock_guard<std::mutex> lock(mutex_);
    LogBackendWrite(severity, message);

    LogEntry entry;
    entry.seq = ++nextSeq_;
    entry.frame = currentFrame_.load(std::memory_order_relaxed);
    entry.timestampMs = static_cast<std::int64_t>(nowMs);
    entry.severity = severity;
    entry.message = message;
    history_.push_back(std::move(entry));
    while (history_.size() > MaxHistoryEntries)
        history_.pop_front();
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
