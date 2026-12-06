#pragma once

#include <cstdarg>
#include <cstdint>
#include <mutex>

namespace Aurora
{

enum class LogSeverity : std::int8_t;

class Log
{
public:
    Log(void);
    ~Log(void);

    void Initialize();
    void Finalize();

    void Error(const char* text, ...);
    void Warning(const char* text, ...);

    void Info(const char* text, ...);

private:
    void WriteFormatted(LogSeverity severity, const char* text, va_list args);

    std::mutex mutex_;
};

extern Log* GLog;

}  // namespace Aurora
