#pragma once

#include "tinygltf/json.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#ifndef GA_ENABLE_PROFILER
#define GA_ENABLE_PROFILER 1
#endif

namespace Aurora
{

struct StartupMilestone
{
    std::string name;
    double timeMs = 0.0;
    std::uint64_t workingSetBytes = 0;
};

struct StartupSpan
{
    std::int32_t id = -1;
    std::int32_t parentId = -1;
    std::uint16_t depth = 0;
    std::uint32_t threadId = 0;
    const char* name = nullptr;
    const char* category = nullptr;
    std::int64_t startNs = 0;
    std::int64_t endNs = 0;
    double startMs = 0.0;
    double endMs = 0.0;
    double durationMs = 0.0;
    double selfMs = 0.0;
    std::uint64_t workingSetStartBytes = 0;
    std::uint64_t workingSetEndBytes = 0;
    bool finished = false;
};

struct StartupAggregatedSpan
{
    std::string name;
    std::string category;
    std::uint32_t callCount = 0;
    double totalMs = 0.0;
    double selfMs = 0.0;
    double maxMs = 0.0;
};

class StartupProfiler
{
public:
    static constexpr std::size_t SummaryAggregatedLimit = 15;

    static StartupProfiler& Get();

    void BeginProcess(const char* appName);
    bool IsActive() const { return active_.load(std::memory_order_relaxed); }
    bool IsCompleted() const;

    void SetMetadata(const std::string& key, nlohmann::json value);
    void MarkMilestone(const char* name);

    std::int32_t BeginScope(const char* name, const char* category);
    void EndScope(std::int32_t index);

    void MarkFirstFrameComplete();

    nlohmann::json ToJson(bool full) const;
    bool WriteJsonFile(const std::filesystem::path& path, std::string& error) const;
    std::vector<std::string> FormatSummaryLines(std::size_t topN = 10) const;

    void ResetForTesting();

private:
    StartupProfiler();

    void FinalizeLocked(std::int64_t nowNs);
    double FindMilestoneMsLocked(const char* name) const;
    double FindSpanDurationMsLocked(const char* name) const;

    std::atomic<bool> active_{false};
    struct Impl;
    Impl* impl_ = nullptr;
};

class ScopedStartupScope
{
public:
    ScopedStartupScope(const char* name, const char* category)
    {
#if GA_ENABLE_PROFILER
        StartupProfiler& profiler = StartupProfiler::Get();
        if (profiler.IsActive())
            index_ = profiler.BeginScope(name, category);
#else
        (void)name;
        (void)category;
#endif
    }

    ~ScopedStartupScope()
    {
#if GA_ENABLE_PROFILER
        if (index_ >= 0)
            StartupProfiler::Get().EndScope(index_);
#endif
    }

    ScopedStartupScope(const ScopedStartupScope&) = delete;
    ScopedStartupScope& operator=(const ScopedStartupScope&) = delete;

private:
#if GA_ENABLE_PROFILER
    std::int32_t index_ = -1;
#endif
};

void RegisterStartupProfilerCVars();

} // namespace Aurora

#define GA_STARTUP_CONCAT_IMPL(a, b) a##b
#define GA_STARTUP_CONCAT(a, b) GA_STARTUP_CONCAT_IMPL(a, b)

#if GA_ENABLE_PROFILER
#define GA_STARTUP_SCOPE(name, category) \
    ::Aurora::ScopedStartupScope GA_STARTUP_CONCAT(_gaStartup_, __LINE__)(name, category)
#define GA_STARTUP_MARK(name) \
    do { if (::Aurora::StartupProfiler::Get().IsActive()) ::Aurora::StartupProfiler::Get().MarkMilestone(name); } while (0)
#else
#define GA_STARTUP_SCOPE(name, category) ((void)0)
#define GA_STARTUP_MARK(name) ((void)0)
#endif
