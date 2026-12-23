#include "Core/StartupProfiler.h"

#include "Core/CmdSystem.h"
#include "Core/Log.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <unordered_map>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <Psapi.h>
#endif

namespace Aurora
{
namespace
{

std::int64_t SteadyNowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::uint32_t CurrentStartupThreadId()
{
    static std::atomic<std::uint32_t> nextId{1};
    thread_local const std::uint32_t id = nextId.fetch_add(1, std::memory_order_relaxed);
    return id;
}

std::vector<std::int32_t>& ThreadStartupSpanStack()
{
    thread_local std::vector<std::int32_t> stack;
    return stack;
}

struct StartupMemorySnapshot
{
    std::uint64_t workingSetBytes = 0;
    std::uint64_t peakWorkingSetBytes = 0;
    bool valid = false;
};

StartupMemorySnapshot QueryStartupMemory()
{
    StartupMemorySnapshot snap;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
    {
        snap.workingSetBytes = static_cast<std::uint64_t>(pmc.WorkingSetSize);
        snap.peakWorkingSetBytes = static_cast<std::uint64_t>(pmc.PeakWorkingSetSize);
        snap.valid = true;
    }
#endif
    return snap;
}

double QueryPreMainMs()
{
#if defined(_WIN32)
    FILETIME creation{};
    FILETIME exitTime{};
    FILETIME kernelTime{};
    FILETIME userTime{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exitTime, &kernelTime, &userTime))
        return 0.0;
    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);

    ULARGE_INTEGER createVal{};
    createVal.LowPart = creation.dwLowDateTime;
    createVal.HighPart = creation.dwHighDateTime;
    ULARGE_INTEGER nowVal{};
    nowVal.LowPart = nowFt.dwLowDateTime;
    nowVal.HighPart = nowFt.dwHighDateTime;

    if (nowVal.QuadPart <= createVal.QuadPart)
        return 0.0;
    // FILETIME ticks are 100-nanosecond intervals.
    const double ms = static_cast<double>(nowVal.QuadPart - createVal.QuadPart) / 10000.0;
    return ms >= 0.0 ? ms : 0.0;
#else
    return 0.0;
#endif
}

struct StartupProfilerCVars
{
    CVar<bool> logStartupSummary{"prof.LogStartupSummary", true, CVarFlags::Engine,
        "Log a compact startup timing summary when the first frame completes."};

    ConsoleCommand startupCmd{"prof.startup",
        "prof.startup [topN] - Print startup timing milestones and top hotspots.",
        [](const Arguments& args) -> CommandResult {
            std::size_t topN = 10;
            if (args.NumArgs() >= 2)
            {
                const int parsed = std::atoi(args.Args(1));
                if (parsed > 0)
                    topN = static_cast<std::size_t>((std::min)(parsed, 64));
            }
            return {true, StartupProfiler::Get().FormatSummaryLines(topN)};
        }};
};

StartupProfilerCVars& GetStartupProfilerCVars()
{
    static StartupProfilerCVars cvars;
    return cvars;
}

} // namespace

struct StartupProfiler::Impl
{
    mutable std::mutex mutex;
    bool started = false;
    bool completed = false;
    std::string appName;
    std::int64_t originNs = 0;
    double preMainMs = 0.0;
    StartupMemorySnapshot initialMemory{};
    StartupMemorySnapshot finalMemory{};
    nlohmann::json metadata = nlohmann::json::object();
    std::vector<StartupMilestone> milestones;
    std::vector<StartupSpan> spans;
    std::vector<StartupAggregatedSpan> aggregated;

    double toWindowMs = -1.0;
    double toDeviceReadyMs = -1.0;
    double toAppInitMs = -1.0;
    double firstFrameMs = -1.0;
    double toFirstFrameMs = -1.0;
    double totalSinceProcessCreateMs = -1.0;
};

StartupProfiler& StartupProfiler::Get()
{
    static StartupProfiler instance;
    return instance;
}

StartupProfiler::StartupProfiler()
    : impl_(new Impl())
{
}

void StartupProfiler::BeginProcess(const char* appName)
{
    const std::int64_t nowNs = SteadyNowNs();
    const double preMainMs = QueryPreMainMs();
    const StartupMemorySnapshot mem = QueryStartupMemory();

    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->started)
        return;

    impl_->started = true;
    impl_->completed = false;
    impl_->appName = appName ? appName : "";
    impl_->originNs = nowNs;
    impl_->preMainMs = preMainMs;
    impl_->initialMemory = mem;
    impl_->finalMemory = mem;
    impl_->milestones.clear();
    impl_->spans.clear();
    impl_->aggregated.clear();
    impl_->milestones.push_back(StartupMilestone{"main_entry", 0.0, mem.workingSetBytes});
    active_.store(true, std::memory_order_release);
}

bool StartupProfiler::IsCompleted() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->completed;
}

void StartupProfiler::SetMetadata(const std::string& key, nlohmann::json value)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->metadata[key] = std::move(value);
}

void StartupProfiler::MarkMilestone(const char* name)
{
    if (!name || !IsActive())
        return;
    const std::int64_t nowNs = SteadyNowNs();
    const StartupMemorySnapshot mem = QueryStartupMemory();

    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->started || impl_->completed)
        return;
    const double timeMs = static_cast<double>(nowNs - impl_->originNs) / 1e6;
    impl_->milestones.push_back(StartupMilestone{name, timeMs >= 0.0 ? timeMs : 0.0, mem.workingSetBytes});
}

std::int32_t StartupProfiler::BeginScope(const char* name, const char* category)
{
    if (!name || !IsActive())
        return -1;
    const std::int64_t nowNs = SteadyNowNs();
    const StartupMemorySnapshot mem = QueryStartupMemory();
    const std::uint32_t tid = CurrentStartupThreadId();
    auto& stack = ThreadStartupSpanStack();

    std::int32_t index = -1;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->started || impl_->completed)
            return -1;

        index = static_cast<std::int32_t>(impl_->spans.size());
        StartupSpan span;
        span.id = index;
        span.parentId = stack.empty() ? -1 : stack.back();
        span.depth = static_cast<std::uint16_t>(stack.size());
        span.threadId = tid;
        span.name = name;
        span.category = category ? category : "general";
        span.startNs = nowNs;
        span.startMs = static_cast<double>(nowNs - impl_->originNs) / 1e6;
        span.workingSetStartBytes = mem.workingSetBytes;
        span.workingSetEndBytes = mem.workingSetBytes;
        impl_->spans.push_back(span);
    }
    stack.push_back(index);
    return index;
}

void StartupProfiler::EndScope(std::int32_t index)
{
    if (index < 0)
        return;
    const std::int64_t nowNs = SteadyNowNs();
    const StartupMemorySnapshot mem = QueryStartupMemory();
    auto& stack = ThreadStartupSpanStack();
    if (!stack.empty() && stack.back() == index)
    {
        stack.pop_back();
    }
    else
    {
        const auto it = std::find(stack.begin(), stack.end(), index);
        if (it != stack.end())
            stack.erase(it);
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (index >= static_cast<std::int32_t>(impl_->spans.size()))
        return;
    auto& span = impl_->spans[static_cast<std::size_t>(index)];
    if (span.finished)
        return;
    span.endNs = nowNs;
    span.endMs = static_cast<double>(nowNs - impl_->originNs) / 1e6;
    const double duration = static_cast<double>(nowNs - span.startNs) / 1e6;
    span.durationMs = duration >= 0.0 ? duration : 0.0;
    span.workingSetEndBytes = mem.workingSetBytes;
    span.finished = true;
}

double StartupProfiler::FindMilestoneMsLocked(const char* name) const
{
    for (const auto& m : impl_->milestones)
    {
        if (m.name == name)
            return m.timeMs;
    }
    return -1.0;
}

double StartupProfiler::FindSpanDurationMsLocked(const char* name) const
{
    for (const auto& s : impl_->spans)
    {
        if (s.finished && s.name && std::string_view(s.name) == name)
            return s.durationMs;
    }
    return -1.0;
}

void StartupProfiler::FinalizeLocked(std::int64_t nowNs)
{
    const std::size_t count = impl_->spans.size();
    std::vector<double> childSumMs(count, 0.0);

    for (std::size_t i = 0; i < count; ++i)
    {
        auto& s = impl_->spans[i];
        if (!s.finished)
        {
            s.endNs = nowNs;
            s.endMs = static_cast<double>(nowNs - impl_->originNs) / 1e6;
            const double duration = static_cast<double>(nowNs - s.startNs) / 1e6;
            s.durationMs = duration >= 0.0 ? duration : 0.0;
            s.workingSetEndBytes = impl_->finalMemory.workingSetBytes;
            s.finished = true;
        }
        if (s.parentId >= 0 && static_cast<std::size_t>(s.parentId) < count)
            childSumMs[static_cast<std::size_t>(s.parentId)] += s.durationMs;
    }

    std::unordered_map<std::string, std::size_t> aggIndex;
    impl_->aggregated.clear();
    for (std::size_t i = 0; i < count; ++i)
    {
        auto& s = impl_->spans[i];
        const double self = s.durationMs - childSumMs[i];
        s.selfMs = self >= 0.0 ? self : 0.0;

        const std::string key = s.name ? s.name : "";
        auto it = aggIndex.find(key);
        if (it == aggIndex.end())
        {
            const std::size_t idx = impl_->aggregated.size();
            aggIndex.emplace(key, idx);
            StartupAggregatedSpan agg;
            agg.name = key;
            agg.category = s.category ? s.category : "general";
            agg.callCount = 1;
            agg.totalMs = s.durationMs;
            agg.selfMs = s.selfMs;
            agg.maxMs = s.durationMs;
            impl_->aggregated.push_back(std::move(agg));
        }
        else
        {
            auto& agg = impl_->aggregated[it->second];
            ++agg.callCount;
            agg.totalMs += s.durationMs;
            agg.selfMs += s.selfMs;
            if (s.durationMs > agg.maxMs)
                agg.maxMs = s.durationMs;
        }
    }

    std::sort(impl_->aggregated.begin(), impl_->aggregated.end(),
        [](const StartupAggregatedSpan& a, const StartupAggregatedSpan& b) {
            return a.totalMs > b.totalMs;
        });

    impl_->toWindowMs = FindMilestoneMsLocked("window_created");
    impl_->toDeviceReadyMs = FindMilestoneMsLocked("device_ready");
    impl_->toAppInitMs = FindMilestoneMsLocked("app_init_done");
    impl_->toFirstFrameMs = FindMilestoneMsLocked("first_frame_present");
    impl_->firstFrameMs = FindSpanDurationMsLocked("first_frame");
    if (impl_->firstFrameMs < 0.0)
    {
        const double beginMs = FindMilestoneMsLocked("first_frame_begin");
        if (beginMs >= 0.0 && impl_->toFirstFrameMs >= beginMs)
            impl_->firstFrameMs = impl_->toFirstFrameMs - beginMs;
    }
    if (impl_->toFirstFrameMs >= 0.0)
        impl_->totalSinceProcessCreateMs = impl_->preMainMs + impl_->toFirstFrameMs;
}

void StartupProfiler::MarkFirstFrameComplete()
{
    const std::int64_t nowNs = SteadyNowNs();
    const StartupMemorySnapshot mem = QueryStartupMemory();
    std::string logLine;

    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->started || impl_->completed)
            return;
        const double timeMs = static_cast<double>(nowNs - impl_->originNs) / 1e6;
        impl_->milestones.push_back(StartupMilestone{
            "first_frame_present", timeMs >= 0.0 ? timeMs : 0.0, mem.workingSetBytes});
        impl_->finalMemory = mem;
        impl_->completed = true;
        active_.store(false, std::memory_order_release);
        FinalizeLocked(nowNs);

        if (GLog && GetStartupProfilerCVars().logStartupSummary.Get())
        {
            char buf[512];
            int pos = std::snprintf(buf, sizeof(buf),
                "Startup[%s]: total=%.1fms (pre_main=%.1fms, wmain->first_frame=%.1fms, device=%.1fms, app_init=%.1fms, first_frame=%.1fms)",
                impl_->appName.c_str(),
                impl_->totalSinceProcessCreateMs,
                impl_->preMainMs,
                impl_->toFirstFrameMs,
                impl_->toDeviceReadyMs,
                impl_->toAppInitMs,
                impl_->firstFrameMs);
            if (pos > 0 && static_cast<std::size_t>(pos) < sizeof(buf) && !impl_->aggregated.empty())
            {
                pos += std::snprintf(buf + pos, sizeof(buf) - static_cast<std::size_t>(pos), " top=");
                const std::size_t topCount = (std::min<std::size_t>)(3, impl_->aggregated.size());
                for (std::size_t i = 0; i < topCount && pos > 0 && static_cast<std::size_t>(pos) < sizeof(buf); ++i)
                {
                    const auto& agg = impl_->aggregated[i];
                    pos += std::snprintf(buf + pos, sizeof(buf) - static_cast<std::size_t>(pos),
                        "%s%s(%.1fms%s)",
                        i == 0 ? "" : ", ",
                        agg.name.c_str(),
                        agg.totalMs,
                        agg.callCount > 1 ? ("x" + std::to_string(agg.callCount)).c_str() : "");
                }
            }
            logLine = buf;
        }
    }

    if (!logLine.empty() && GLog)
        GLog->Info("%s", logLine.c_str());
}

nlohmann::json StartupProfiler::ToJson(bool full) const
{
    using nlohmann::json;
    std::lock_guard<std::mutex> lock(impl_->mutex);

    auto optMs = [](double v) -> json { return v >= 0.0 ? json(v) : json(nullptr); };

    json summary{
        {"pre_main_ms", impl_->preMainMs},
        {"to_window_ms", optMs(impl_->toWindowMs)},
        {"to_device_ready_ms", optMs(impl_->toDeviceReadyMs)},
        {"to_app_init_ms", optMs(impl_->toAppInitMs)},
        {"first_frame_ms", optMs(impl_->firstFrameMs)},
        {"to_first_frame_ms", optMs(impl_->toFirstFrameMs)},
        {"total_since_process_create_ms", optMs(impl_->totalSinceProcessCreateMs)},
        {"memory_valid", impl_->finalMemory.valid},
        {"initial_working_set_bytes", impl_->initialMemory.workingSetBytes},
        {"working_set_bytes", impl_->finalMemory.workingSetBytes},
        {"peak_working_set_bytes", impl_->finalMemory.peakWorkingSetBytes},
    };

    json milestones = json::array();
    for (const auto& m : impl_->milestones)
    {
        milestones.push_back(json{
            {"name", m.name},
            {"time_ms", m.timeMs},
            {"working_set_bytes", m.workingSetBytes},
        });
    }

    json topLevel = json::array();
    for (const auto& s : impl_->spans)
    {
        if (s.parentId == -1)
        {
            topLevel.push_back(json{
                {"name", s.name ? s.name : ""},
                {"category", s.category ? s.category : "general"},
                {"start_ms", s.startMs},
                {"end_ms", s.endMs},
                {"duration_ms", s.durationMs},
                {"self_ms", s.selfMs},
                {"working_set_delta_bytes",
                    static_cast<std::int64_t>(s.workingSetEndBytes) - static_cast<std::int64_t>(s.workingSetStartBytes)},
            });
        }
    }

    const std::size_t aggLimit = full ? impl_->aggregated.size()
                                      : (std::min)(impl_->aggregated.size(), SummaryAggregatedLimit);
    json aggregated = json::array();
    for (std::size_t i = 0; i < aggLimit; ++i)
    {
        const auto& a = impl_->aggregated[i];
        aggregated.push_back(json{
            {"name", a.name},
            {"category", a.category},
            {"call_count", a.callCount},
            {"total_ms", a.totalMs},
            {"self_ms", a.selfMs},
            {"max_ms", a.maxMs},
        });
    }

    const bool truncated = !full && (impl_->aggregated.size() > aggLimit || !impl_->spans.empty());
    json omitted = json::array();
    if (!full)
    {
        if (impl_->aggregated.size() > aggLimit)
            omitted.push_back("aggregated[" + std::to_string(aggLimit) + "..]");
        if (!impl_->spans.empty())
            omitted.push_back("spans");
    }

    json doc{
        {"schema_version", 1},
        {"app", impl_->appName},
        {"completed", impl_->completed},
        {"metadata", impl_->metadata},
        {"summary", std::move(summary)},
        {"milestones", std::move(milestones)},
        {"top_level_spans", std::move(topLevel)},
        {"aggregated", std::move(aggregated)},
        {"truncated", truncated},
        {"omitted", std::move(omitted)},
    };

    if (full)
    {
        json spans = json::array();
        for (const auto& s : impl_->spans)
        {
            spans.push_back(json{
                {"id", s.id},
                {"parent_id", s.parentId},
                {"depth", s.depth},
                {"thread_id", s.threadId},
                {"name", s.name ? s.name : ""},
                {"category", s.category ? s.category : "general"},
                {"start_ms", s.startMs},
                {"end_ms", s.endMs},
                {"duration_ms", s.durationMs},
                {"self_ms", s.selfMs},
                {"working_set_start_bytes", s.workingSetStartBytes},
                {"working_set_end_bytes", s.workingSetEndBytes},
            });
        }
        doc["spans"] = std::move(spans);
    }

    return doc;
}

bool StartupProfiler::WriteJsonFile(const std::filesystem::path& path, std::string& error) const
{
    error.clear();
    if (path.empty())
    {
        error = "Startup profile output path is empty.";
        return false;
    }

    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty())
    {
        std::filesystem::create_directories(parent, ec);
        if (ec)
        {
            error = "Failed to create output directory: " + ec.message();
            return false;
        }
    }

    const std::string payload = ToJson(true).dump(2) + "\n";
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file)
    {
        error = "Failed to open startup profile output file: " + path.u8string();
        return false;
    }
    file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    file.close();
    if (!file)
    {
        error = "Failed to write startup profile output file: " + path.u8string();
        return false;
    }
    return true;
}

std::vector<std::string> StartupProfiler::FormatSummaryLines(std::size_t topN) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    std::vector<std::string> lines;
    char buf[256];
    std::snprintf(buf, sizeof(buf),
        "Startup[%s] completed=%s total=%.1fms (pre_main=%.1fms, wmain->first_frame=%.1fms)",
        impl_->appName.c_str(),
        impl_->completed ? "true" : "false",
        impl_->totalSinceProcessCreateMs,
        impl_->preMainMs,
        impl_->toFirstFrameMs);
    lines.emplace_back(buf);

    std::snprintf(buf, sizeof(buf),
        "  milestones: window=%.1fms device=%.1fms app_init=%.1fms first_frame=%.1fms ws=%.1fMB peak=%.1fMB",
        impl_->toWindowMs,
        impl_->toDeviceReadyMs,
        impl_->toAppInitMs,
        impl_->firstFrameMs,
        static_cast<double>(impl_->finalMemory.workingSetBytes) / (1024.0 * 1024.0),
        static_cast<double>(impl_->finalMemory.peakWorkingSetBytes) / (1024.0 * 1024.0));
    lines.emplace_back(buf);

    const std::size_t count = (std::min)(topN, impl_->aggregated.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& a = impl_->aggregated[i];
        std::snprintf(buf, sizeof(buf),
            "  [%zu] %s (%s): total=%.2fms self=%.2fms max=%.2fms calls=%u",
            i + 1, a.name.c_str(), a.category.c_str(),
            a.totalMs, a.selfMs, a.maxMs, a.callCount);
        lines.emplace_back(buf);
    }
    return lines;
}

void StartupProfiler::ResetForTesting()
{
    active_.store(false, std::memory_order_release);
    ThreadStartupSpanStack().clear();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->started = false;
    impl_->completed = false;
    impl_->appName.clear();
    impl_->originNs = 0;
    impl_->preMainMs = 0.0;
    impl_->initialMemory = {};
    impl_->finalMemory = {};
    impl_->metadata = nlohmann::json::object();
    impl_->milestones.clear();
    impl_->spans.clear();
    impl_->aggregated.clear();
    impl_->toWindowMs = -1.0;
    impl_->toDeviceReadyMs = -1.0;
    impl_->toAppInitMs = -1.0;
    impl_->firstFrameMs = -1.0;
    impl_->toFirstFrameMs = -1.0;
    impl_->totalSinceProcessCreateMs = -1.0;
}

void RegisterStartupProfilerCVars()
{
    GetStartupProfilerCVars();
}

} // namespace Aurora
