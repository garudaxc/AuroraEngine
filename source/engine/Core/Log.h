#pragma once

#include "Core/LogBackend.h"

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace Aurora
{

struct LogEntry
{
    std::uint64_t seq = 0;
    std::uint64_t frame = 0;
    std::int64_t timestampMs = 0;
    LogSeverity severity = LogSeverity::Info;
    std::string message;
};

class Log
{
public:
    static constexpr std::size_t MaxHistoryEntries = 2048;

    Log(void);
    ~Log(void);

    void Initialize();
    void Finalize();

    void Error(const char* text, ...);
    void Warning(const char* text, ...);

    void Info(const char* text, ...);

    void SetCurrentFrame(std::uint64_t frame);
    std::uint64_t LatestSeq() const;
    // LogSeverity ordering is Error(0) < Warning(1) < Info(2); entries with severity <= minSeverity match.
    std::vector<LogEntry> QueryLogs(std::uint64_t sinceSeq, LogSeverity minSeverity, std::size_t limit,
        bool* truncated = nullptr) const;
    void ClearHistory();

private:
    void WriteFormatted(LogSeverity severity, const char* text, va_list args);

    mutable std::mutex mutex_;
    std::atomic<std::uint64_t> currentFrame_{0};
    std::uint64_t nextSeq_ = 0;
    std::deque<LogEntry> history_;
};

extern Log* GLog;

}  // namespace Aurora
