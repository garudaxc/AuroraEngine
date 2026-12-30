#include "Core/Profiler.h"
#include "Core/FrameCapture.h"

#include "Core/CmdSystem.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>

#if defined(_WIN32)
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

std::uint32_t CurrentThreadIdHash()
{
    static const std::atomic<std::uint32_t> nextId{1};
    thread_local const std::uint32_t id = []() {
        return const_cast<std::atomic<std::uint32_t>&>(nextId).fetch_add(1, std::memory_order_relaxed);
    }();
    return id;
}

std::uint64_t HashCombine(std::uint64_t seed, std::uint64_t value)
{
    seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2);
    return seed;
}

std::uint64_t HashCString(const char* s)
{
    if (!s)
        return 0;
    std::uint64_t h = 14695981039346656037ull;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p)
    {
        h ^= *p;
        h *= 1099511628211ull;
    }
    return h;
}

std::string LowerAscii(std::string_view sv)
{
    std::string out(sv);
    for (char& ch : out)
    {
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

std::string FormatCountShort(std::uint64_t value)
{
    char buf[64];
    if (value >= 1000000000ull)
        std::snprintf(buf, sizeof(buf), "%.2fB", static_cast<double>(value) / 1e9);
    else if (value >= 1000000ull)
        std::snprintf(buf, sizeof(buf), "%.2fM", static_cast<double>(value) / 1e6);
    else if (value >= 1000ull)
        std::snprintf(buf, sizeof(buf), "%.2fK", static_cast<double>(value) / 1e3);
    else
        std::snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(value));
    return buf;
}

struct ScopeRollingStats
{
    double emaMs = 0.0;
    double peakMs = 0.0;
    bool initialized = false;
};

struct ActiveScopeEntry
{
    std::int32_t eventIndex = -1;
    std::uint32_t startDraws = 0;
    std::uint32_t startDispatches = 0;
    std::uint64_t startTris = 0;
};

std::vector<ActiveScopeEntry>& ThreadScopeStack()
{
    thread_local std::vector<ActiveScopeEntry> stack;
    return stack;
}

struct ProfilerCVars
{
    CVar<bool> enabled{"prof.Enabled", false, CVarFlags::Engine,
        "Enable CPU scope and RHI performance profiling capture. Default is off."};
    CVar<std::int32_t> overlayMode{"prof.OverlayMode", 0, CVarFlags::Engine, {0, 2},
        "Profiler overlay mode: 0=Off, 1=Compact HUD, 2=Full Profiler."};
    CVar<float> targetFps{"prof.TargetFps", 60.0f, CVarFlags::Engine, {15.0f, 360.0f},
        "Target frame rate used for profiler budget lines and color thresholds."};

    ConsoleCommand statCmd{"stat",
        "stat <fps|unit|render|profiler|all|off|none> - Control performance profiling overlay.",
        [](const Arguments& args) -> CommandResult {
            Profiler& prof = Profiler::Get();
            if (args.NumArgs() < 2)
            {
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                    "Usage: stat <fps|unit|render|profiler|all|off|none>  (enabled=%s, mode=%d)",
                    prof.IsEnabled() ? "true" : "false", prof.OverlayMode());
                return {true, {buf}};
            }
            const std::string mode = LowerAscii(args.Args(1));
            if (mode == "fps" || mode == "unit" || mode == "render")
            {
                prof.SetEnabled(true);
                prof.SetOverlayMode(1);
                return {true, {"Profiler enabled (Compact HUD)."}};
            }
            if (mode == "profiler" || mode == "all")
            {
                prof.SetEnabled(true);
                prof.SetOverlayMode(2);
                return {true, {"Profiler enabled (Full Window)."}};
            }
            if (mode == "off" || mode == "none")
            {
                prof.SetOverlayMode(0);
                prof.SetEnabled(false);
                return {true, {"Profiler disabled."}};
            }
            return {false, {"Unknown stat mode: " + mode + ". Use fps|unit|render|profiler|all|off|none."}};
        }};

    ConsoleCommand pauseCmd{"prof.pause",
        "prof.pause - Freeze profiler history snapshots for inspection.",
        [](const Arguments&) -> CommandResult {
            Profiler::Get().SetPaused(true);
            return {true, {"Profiler paused."}};
        }};

    ConsoleCommand resumeCmd{"prof.resume",
        "prof.resume - Resume profiler history capture.",
        [](const Arguments&) -> CommandResult {
            Profiler::Get().SetPaused(false);
            return {true, {"Profiler resumed."}};
        }};

    ConsoleCommand resetCmd{"prof.reset",
        "prof.reset - Clear profiler history frames and peak timings.",
        [](const Arguments&) -> CommandResult {
            Profiler::Get().ResetHistory();
            return {true, {"Profiler history reset."}};
        }};

    ConsoleCommand summaryCmd{"prof.summary",
        "prof.summary [topN] - Print the latest frame summary and top CPU hotspots.",
        [](const Arguments& args) -> CommandResult {
            std::size_t topN = 10;
            if (args.NumArgs() >= 2)
            {
                const int parsed = std::atoi(args.Args(1));
                if (parsed > 0)
                    topN = static_cast<std::size_t>(std::min(parsed, 64));
            }
            return {true, Profiler::Get().FormatSummaryLines(topN)};
        }};
};

ProfilerCVars& GetProfilerCVars()
{
    static ProfilerCVars cvars;
    return cvars;
}

MemoryStats QueryProcessMemory()
{
    MemoryStats stats;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
    {
        stats.workingSetBytes = static_cast<std::uint64_t>(pmc.WorkingSetSize);
        stats.peakWorkingSetBytes = static_cast<std::uint64_t>(pmc.PeakWorkingSetSize);
        stats.privateBytes = static_cast<std::uint64_t>(pmc.PrivateUsage);
        stats.valid = true;
    }
#endif
    return stats;
}

} // namespace

const char* ProfileCategoryName(ProfileCategory category)
{
    switch (category)
    {
    case ProfileCategory::Frame: return "Frame";
    case ProfileCategory::Update: return "Update";
    case ProfileCategory::Animation: return "Animation";
    case ProfileCategory::Skinning: return "Skinning";
    case ProfileCategory::Shadow: return "Shadow";
    case ProfileCategory::Render: return "Render";
    case ProfileCategory::PostProcess: return "PostProcess";
    case ProfileCategory::UI: return "UI";
    case ProfileCategory::Present: return "Present";
    case ProfileCategory::Resource: return "Resource";
    case ProfileCategory::General: return "General";
    case ProfileCategory::Count: break;
    }
    return "Unknown";
}

struct Profiler::Impl
{
    std::atomic<bool> enabled{false};
    std::atomic<bool> capturing{false};
    std::atomic<bool> paused{false};
    std::atomic<std::int32_t> overlayMode{0};
    std::atomic<float> targetFps{60.0f};
    std::atomic<bool> cvarsRegistered{false};

    std::uint32_t mainThreadId = 0;
    std::int64_t frameStartNs = 0;
    std::int64_t lastMemorySampleNs = 0;
    std::uint64_t nextFrameIndex = 1;
    std::uint64_t totalFramesCaptured = 0;
    std::uint32_t droppedEvents = 0;

    std::mutex eventMutex;
    std::vector<ProfileEvent> activeEvents;
    RenderStats activeRenderStats{};
    std::uint64_t lastPresentQueued = 0;
    std::uint64_t lastPresentSkipped = 0;
    std::uint32_t lastGpuStageCount = 0;
    std::array<double, 4> lastGpuStageMs{};
    std::array<const char*, 4> lastGpuStageNames{};

    std::array<FrameSnapshot, HistoryCapacity> history{};
    std::size_t historyHead = 0;
    std::size_t historyCount = 0;
    ProfilerSummary summary{};
    MemoryStats memory{};

    std::unordered_map<std::uint64_t, ScopeRollingStats> hierarchyRolling;
    std::unordered_map<std::uint64_t, ScopeRollingStats> flatRolling;

    // Reusable scratch buffers to minimize per-frame allocations.
    std::vector<std::int64_t> childDurationScratch;
    std::vector<double> sortTimesScratch;
    std::vector<std::int32_t> eventToNodeScratch;
    std::vector<std::uint64_t> nodeHashScratch;
    std::unordered_map<std::uint64_t, std::int32_t> siblingNodeScratch;
    std::unordered_map<std::uint64_t, std::size_t> flatIndexScratch;
    std::unordered_map<const char*, std::uint32_t> flatDepthScratch;

    Impl()
    {
        activeEvents.reserve(MaxEventsPerFrame);
    }
};

Profiler& Profiler::Get()
{
    static Profiler instance;
    return instance;
}

Profiler::Profiler()
    : impl_(new Impl())
{
}

void Profiler::MarkCVarsRegistered()
{
    impl_->cvarsRegistered.store(true, std::memory_order_release);
}

void Profiler::SyncFromCVars()
{
    if (!impl_->cvarsRegistered.load(std::memory_order_acquire))
        return;
    const auto& cvars = GetProfilerCVars();
    impl_->enabled.store(cvars.enabled.Get(), std::memory_order_relaxed);
    impl_->overlayMode.store(cvars.overlayMode.Get(), std::memory_order_relaxed);
    impl_->targetFps.store(cvars.targetFps.Get(), std::memory_order_relaxed);
}

bool Profiler::IsEnabled() const
{
    if (impl_->cvarsRegistered.load(std::memory_order_acquire))
        return GetProfilerCVars().enabled.Get();
    return impl_->enabled.load(std::memory_order_relaxed);
}

void Profiler::SetEnabled(bool enabled)
{
    impl_->enabled.store(enabled, std::memory_order_relaxed);
    if (!enabled)
        impl_->capturing.store(false, std::memory_order_release);
    if (impl_->cvarsRegistered.load(std::memory_order_acquire))
        GetProfilerCVars().enabled.Set(enabled, CVarPriority::OverrideConsole);
}

bool Profiler::IsCapturing() const
{
    return impl_->capturing.load(std::memory_order_acquire);
}

bool Profiler::IsPaused() const
{
    return impl_->paused.load(std::memory_order_relaxed);
}

void Profiler::SetPaused(bool paused)
{
    if (paused) FrameCapture::Cancel();
    impl_->paused.store(paused, std::memory_order_relaxed);
}

void Profiler::ResetHistory()
{
    FrameCapture::Cancel();
    std::lock_guard<std::mutex> lock(impl_->eventMutex);
    impl_->historyHead = 0;
    impl_->historyCount = 0;
    impl_->totalFramesCaptured = 0;
    impl_->summary = {};
    impl_->hierarchyRolling.clear();
    impl_->flatRolling.clear();
}

std::int32_t Profiler::OverlayMode() const
{
    if (impl_->cvarsRegistered.load(std::memory_order_acquire))
        return GetProfilerCVars().overlayMode.Get();
    return impl_->overlayMode.load(std::memory_order_relaxed);
}

void Profiler::SetOverlayMode(std::int32_t mode)
{
    mode = std::clamp<std::int32_t>(mode, 0, 2);
    impl_->overlayMode.store(mode, std::memory_order_relaxed);
    if (impl_->cvarsRegistered.load(std::memory_order_acquire))
        GetProfilerCVars().overlayMode.Set(mode, CVarPriority::OverrideConsole);
}

float Profiler::TargetFps() const
{
    if (impl_->cvarsRegistered.load(std::memory_order_acquire))
        return GetProfilerCVars().targetFps.Get();
    return impl_->targetFps.load(std::memory_order_relaxed);
}

void Profiler::SetTargetFps(float fps)
{
    fps = std::clamp(fps, 15.0f, 360.0f);
    impl_->targetFps.store(fps, std::memory_order_relaxed);
    if (impl_->cvarsRegistered.load(std::memory_order_acquire))
        GetProfilerCVars().targetFps.Set(fps, CVarPriority::OverrideConsole);
}

void Profiler::BeginFrame()
{
    SyncFromCVars();
    if (!impl_->enabled.load(std::memory_order_relaxed))
    {
        impl_->capturing.store(false, std::memory_order_release);
        FrameCapture::Cancel();
        return;
    }

    auto& stack = ThreadScopeStack();
    stack.clear();

    const std::int64_t nowNs = SteadyNowNs();
    {
        std::lock_guard<std::mutex> lock(impl_->eventMutex);
        impl_->mainThreadId = CurrentThreadIdHash();
        impl_->frameStartNs = nowNs;
        impl_->activeEvents.clear();
        impl_->droppedEvents = 0;
        impl_->activeRenderStats = {};
        impl_->activeRenderStats.presentQueued = impl_->lastPresentQueued;
        impl_->activeRenderStats.presentSkipped = impl_->lastPresentSkipped;
        impl_->activeRenderStats.gpuStageCount = impl_->lastGpuStageCount;
        impl_->activeRenderStats.gpuStageMs = impl_->lastGpuStageMs;
        impl_->activeRenderStats.gpuStageNames = impl_->lastGpuStageNames;
    }
    if (!IsPaused()) FrameCapture::Begin(nowNs);
    SampleMemoryIfDue(nowNs);
    impl_->capturing.store(true, std::memory_order_release);
}

void Profiler::EndFrame()
{
    if (!impl_->capturing.exchange(false, std::memory_order_acq_rel))
        return;

    const std::int64_t endNs = SteadyNowNs();
    const std::int64_t relEndNs = endNs >= impl_->frameStartNs ? (endNs - impl_->frameStartNs) : 0;
    const double frameTimeMs = static_cast<double>(relEndNs) * 1e-6;

    // Close any unclosed main-thread scopes defensively.
    auto& stack = ThreadScopeStack();
    while (!stack.empty())
    {
        const ActiveScopeEntry entry = stack.back();
        stack.pop_back();
        if (entry.eventIndex >= 0 && static_cast<std::size_t>(entry.eventIndex) < impl_->activeEvents.size())
        {
            auto& ev = impl_->activeEvents[static_cast<std::size_t>(entry.eventIndex)];
            ev.endNs = relEndNs;
            ev.drawCalls = impl_->activeRenderStats.drawCalls >= entry.startDraws
                ? (impl_->activeRenderStats.drawCalls - entry.startDraws) : 0u;
            ev.computeDispatches = impl_->activeRenderStats.computeDispatches >= entry.startDispatches
                ? (impl_->activeRenderStats.computeDispatches - entry.startDispatches) : 0u;
            ev.triangles = impl_->activeRenderStats.triangles >= entry.startTris
                ? (impl_->activeRenderStats.triangles - entry.startTris) : 0u;
        }
    }

    if (!impl_->paused.load(std::memory_order_relaxed))
    {
        AggregateAndPublish(frameTimeMs);
        if (FrameCapture::Active()) FrameCapture::End(*LatestFrame());
    }
}

std::int32_t Profiler::BeginScope(const char* name, ProfileCategory category)
{
    if (!IsCapturing() || !name)
        return -1;

    const std::uint32_t tid = CurrentThreadIdHash();
    const bool isMain = (tid == impl_->mainThreadId);
    auto& stack = ThreadScopeStack();
    const std::int64_t relStart = SteadyNowNs() - impl_->frameStartNs;

    auto recordLocked = [&]() -> std::int32_t {
        if (impl_->activeEvents.size() >= MaxEventsPerFrame)
        {
            ++impl_->droppedEvents;
            return -1;
        }
        const std::int32_t idx = static_cast<std::int32_t>(impl_->activeEvents.size());
        const std::int32_t parentIdx = stack.empty() ? -1 : stack.back().eventIndex;
        const std::uint16_t depth = static_cast<std::uint16_t>(stack.size());

        ProfileEvent ev{};
        ev.name = name;
        ev.category = category;
        ev.parentIndex = parentIdx;
        ev.depth = depth;
        ev.threadId = tid;
        ev.startNs = relStart >= 0 ? relStart : 0;
        ev.endNs = ev.startNs;
        impl_->activeEvents.push_back(ev);

        stack.push_back({
            idx,
            impl_->activeRenderStats.drawCalls,
            impl_->activeRenderStats.computeDispatches,
            impl_->activeRenderStats.triangles
        });
        return idx;
    };

    if (isMain)
        return recordLocked();

    std::lock_guard<std::mutex> lock(impl_->eventMutex);
    return recordLocked();
}

void Profiler::EndScope(std::int32_t eventIndex)
{
    if (eventIndex < 0)
        return;

    const std::uint32_t tid = CurrentThreadIdHash();
    const bool isMain = (tid == impl_->mainThreadId);
    auto& stack = ThreadScopeStack();
    const std::int64_t relEnd = SteadyNowNs() - impl_->frameStartNs;

    auto finishLocked = [&]() {
        if (static_cast<std::size_t>(eventIndex) >= impl_->activeEvents.size())
            return;

        ActiveScopeEntry entry{eventIndex, 0, 0, 0};
        bool found = false;
        while (!stack.empty())
        {
            const ActiveScopeEntry top = stack.back();
            stack.pop_back();
            if (top.eventIndex == eventIndex)
            {
                entry = top;
                found = true;
                break;
            }
        }

        auto& ev = impl_->activeEvents[static_cast<std::size_t>(eventIndex)];
        ev.endNs = relEnd >= ev.startNs ? relEnd : ev.startNs;
        if (found)
        {
            ev.drawCalls = impl_->activeRenderStats.drawCalls >= entry.startDraws
                ? (impl_->activeRenderStats.drawCalls - entry.startDraws) : 0u;
            ev.computeDispatches = impl_->activeRenderStats.computeDispatches >= entry.startDispatches
                ? (impl_->activeRenderStats.computeDispatches - entry.startDispatches) : 0u;
            ev.triangles = impl_->activeRenderStats.triangles >= entry.startTris
                ? (impl_->activeRenderStats.triangles - entry.startTris) : 0u;
        }
    };

    if (isMain)
    {
        finishLocked();
        return;
    }

    std::lock_guard<std::mutex> lock(impl_->eventMutex);
    finishLocked();
}

void Profiler::RecordDrawCall(std::int8_t primType, std::uint32_t indexCount, std::uint32_t instanceCount,
    bool indexed, bool instanced)
{
    if (!IsCapturing())
        return;

    const std::uint64_t inst = instanced ? static_cast<std::uint64_t>(instanceCount) : 1ull;
    if (indexCount == 0 || inst == 0)
        return;

    auto& stats = impl_->activeRenderStats;
    ++stats.drawCalls;
    if (instanced)
        ++stats.drawInstancedCalls;
    else if (indexed)
        ++stats.drawIndexedCalls;
    else
        ++stats.drawNonIndexedCalls;

    // Matches RenderOperator::EPrimitiveType:
    // 0=POINT_LIST, 1=PT_LINELIST, 2=PT_LINESTRIP, 3=PT_TRIANGLELIST, 4=PT_TRIANGLESTRIP
    switch (primType)
    {
    case 0:
        stats.points += static_cast<std::uint64_t>(indexCount) * inst;
        break;
    case 1:
        stats.lines += (static_cast<std::uint64_t>(indexCount) / 2ull) * inst;
        break;
    case 2:
        if (indexCount >= 2u)
            stats.lines += static_cast<std::uint64_t>(indexCount - 1u) * inst;
        break;
    case 3:
        stats.triangles += (static_cast<std::uint64_t>(indexCount) / 3ull) * inst;
        break;
    case 4:
        if (indexCount >= 3u)
            stats.triangles += static_cast<std::uint64_t>(indexCount - 2u) * inst;
        break;
    default:
        break;
    }

    stats.vertices += static_cast<std::uint64_t>(indexCount) * inst;
    if (instanced)
        stats.instances += inst;
}

void Profiler::RecordIndirectDrawCall()
{
    if (!IsCapturing())
        return;
    auto& stats = impl_->activeRenderStats;
    ++stats.drawCalls;
    ++stats.drawIndexedCalls;
    ++stats.drawInstancedCalls;
    ++stats.drawIndirectCalls;
}

void Profiler::RecordComputeDispatch(std::uint32_t count)
{
    if (!IsCapturing() || count == 0)
        return;
    impl_->activeRenderStats.computeDispatches += count;
}

void Profiler::RecordRenderPass(std::uint32_t count)
{
    if (!IsCapturing() || count == 0)
        return;
    impl_->activeRenderStats.renderPasses += count;
}

void Profiler::RecordShaderBind(std::uint32_t count)
{
    if (!IsCapturing() || count == 0)
        return;
    impl_->activeRenderStats.shaderBinds += count;
}

void Profiler::RecordTextureBind(std::uint32_t count)
{
    if (!IsCapturing() || count == 0)
        return;
    impl_->activeRenderStats.textureBinds += count;
}

void Profiler::RecordPipelineStateChange(std::uint32_t count)
{
    if (!IsCapturing() || count == 0)
        return;
    impl_->activeRenderStats.pipelineStateChanges += count;
}

void Profiler::RecordBufferUpdate(std::size_t byteSize)
{
    if (!IsCapturing())
        return;
    ++impl_->activeRenderStats.bufferUpdates;
    impl_->activeRenderStats.bufferUploadBytes += static_cast<std::uint64_t>(byteSize);
}

void Profiler::RecordUiDrawStats(std::uint32_t drawCalls, std::uint64_t triangles, std::uint64_t vertices)
{
    if (!IsCapturing())
        return;
    impl_->activeRenderStats.uiDrawCalls += drawCalls;
    impl_->activeRenderStats.uiTriangles += triangles;
    impl_->activeRenderStats.uiVertices += vertices;
}

void Profiler::SetPresentationStats(std::uint64_t queued, std::uint64_t skipped)
{
    impl_->lastPresentQueued = queued;
    impl_->lastPresentSkipped = skipped;
    if (IsCapturing())
    {
        impl_->activeRenderStats.presentQueued = queued;
        impl_->activeRenderStats.presentSkipped = skipped;
    }
}

void Profiler::SetGpuStageTimes(const char* const* names, const double* ms, std::uint32_t count)
{
    if (!names || !ms)
        return;
    const std::uint32_t clamped = std::min<std::uint32_t>(count, 4u);
    impl_->lastGpuStageCount = clamped;
    for (std::uint32_t i = 0; i < clamped; ++i)
    {
        impl_->lastGpuStageNames[i] = names[i];
        impl_->lastGpuStageMs[i] = ms[i];
    }
    if (IsCapturing())
    {
        impl_->activeRenderStats.gpuStageCount = clamped;
        impl_->activeRenderStats.gpuStageNames = impl_->lastGpuStageNames;
        impl_->activeRenderStats.gpuStageMs = impl_->lastGpuStageMs;
    }
}

void Profiler::SampleMemoryIfDue(std::int64_t nowNs)
{
    constexpr std::int64_t MemorySampleIntervalNs = 500'000'000ll;
    if (impl_->lastMemorySampleNs != 0 && (nowNs - impl_->lastMemorySampleNs) < MemorySampleIntervalNs)
        return;
    impl_->lastMemorySampleNs = nowNs;
    impl_->memory = QueryProcessMemory();
}

void Profiler::AggregateAndPublish(double frameTimeMs)
{
    std::lock_guard<std::mutex> lock(impl_->eventMutex);

    FrameSnapshot& dst = impl_->history[impl_->historyHead];
    dst.frameIndex = impl_->nextFrameIndex++;
    dst.frameTimeMs = frameTimeMs;
    dst.categoryMs.fill(0.0);
    dst.renderStats = impl_->activeRenderStats;
    dst.droppedEvents = impl_->droppedEvents;

    dst.events.clear();
    dst.events.insert(dst.events.end(), impl_->activeEvents.begin(), impl_->activeEvents.end());

    const std::size_t n = dst.events.size();
    impl_->childDurationScratch.assign(n, 0);
    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& ev = dst.events[i];
        const std::int64_t dur = ev.endNs >= ev.startNs ? (ev.endNs - ev.startNs) : 0;
        if (ev.parentIndex >= 0 && static_cast<std::size_t>(ev.parentIndex) < n)
            impl_->childDurationScratch[static_cast<std::size_t>(ev.parentIndex)] += dur;
    }

    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& ev = dst.events[i];
        const std::int64_t dur = ev.endNs >= ev.startNs ? (ev.endNs - ev.startNs) : 0;
        const std::int64_t selfNs = dur > impl_->childDurationScratch[i]
            ? (dur - impl_->childDurationScratch[i]) : 0;
        const auto catIdx = static_cast<std::size_t>(ev.category);
        if (catIdx < dst.categoryMs.size())
            dst.categoryMs[catIdx] += static_cast<double>(selfNs) * 1e-6;
    }

    // Build merged call hierarchy preserving tree order.
    dst.hierarchyNodes.clear();
    impl_->eventToNodeScratch.assign(n, -1);
    impl_->nodeHashScratch.clear();
    impl_->siblingNodeScratch.clear();

    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& ev = dst.events[i];
        const std::int32_t parentNode =
            (ev.parentIndex >= 0 && static_cast<std::size_t>(ev.parentIndex) < n)
                ? impl_->eventToNodeScratch[static_cast<std::size_t>(ev.parentIndex)]
                : -1;
        const std::uint64_t parentHash =
            parentNode >= 0 ? impl_->nodeHashScratch[static_cast<std::size_t>(parentNode)] : 0xCBF29CE484222325ull;
        const std::uint64_t key = HashCombine(parentHash, HashCString(ev.name));

        const std::int64_t dur = ev.endNs >= ev.startNs ? (ev.endNs - ev.startNs) : 0;
        const std::int64_t selfNs = dur > impl_->childDurationScratch[i]
            ? (dur - impl_->childDurationScratch[i]) : 0;
        const double inclMs = static_cast<double>(dur) * 1e-6;
        const double selfMs = static_cast<double>(selfNs) * 1e-6;

        auto it = impl_->siblingNodeScratch.find(key);
        std::int32_t nodeIdx = -1;
        if (it == impl_->siblingNodeScratch.end())
        {
            nodeIdx = static_cast<std::int32_t>(dst.hierarchyNodes.size());
            AggregatedScope node{};
            node.name = ev.name;
            node.category = ev.category;
            node.depth = ev.depth;
            node.parentNode = parentNode;
            node.inclusiveMs = inclMs;
            node.selfMs = selfMs;
            node.callCount = 1;
            node.drawCalls = ev.drawCalls;
            node.computeDispatches = ev.computeDispatches;
            node.triangles = ev.triangles;
            dst.hierarchyNodes.push_back(node);
            impl_->nodeHashScratch.push_back(key);
            impl_->siblingNodeScratch.emplace(key, nodeIdx);
        }
        else
        {
            nodeIdx = it->second;
            auto& node = dst.hierarchyNodes[static_cast<std::size_t>(nodeIdx)];
            node.inclusiveMs += inclMs;
            node.selfMs += selfMs;
            ++node.callCount;
            node.drawCalls += ev.drawCalls;
            node.computeDispatches += ev.computeDispatches;
            node.triangles += ev.triangles;
        }
        impl_->eventToNodeScratch[i] = nodeIdx;
    }

    for (std::size_t i = 0; i < dst.hierarchyNodes.size(); ++i)
    {
        auto& node = dst.hierarchyNodes[i];
        auto& rolling = impl_->hierarchyRolling[impl_->nodeHashScratch[i]];
        if (!rolling.initialized)
        {
            rolling.emaMs = node.inclusiveMs;
            rolling.peakMs = node.inclusiveMs;
            rolling.initialized = true;
        }
        else
        {
            rolling.emaMs = rolling.emaMs * 0.90 + node.inclusiveMs * 0.10;
            rolling.peakMs = (std::max)(rolling.peakMs, node.inclusiveMs);
        }
        node.avgInclusiveMs = rolling.emaMs;
        node.peakInclusiveMs = rolling.peakMs;
    }

    // Build flat hotspots by function name (avoid double-counting recursive inclusive time & draws).
    dst.flatHotspots.clear();
    impl_->flatIndexScratch.clear();
    impl_->flatDepthScratch.clear();

    auto updateFlat = [&](const std::vector<ProfileEvent>& events) {
        std::vector<std::uint8_t> isRecursive(events.size(), 0);
        for (std::size_t i = 0; i < events.size(); ++i)
        {
            const auto& ev = events[i];
            std::int32_t p = ev.parentIndex;
            while (p >= 0 && static_cast<std::size_t>(p) < events.size())
            {
                if (events[static_cast<std::size_t>(p)].name == ev.name ||
                    (events[static_cast<std::size_t>(p)].name && ev.name &&
                        std::strcmp(events[static_cast<std::size_t>(p)].name, ev.name) == 0))
                {
                    isRecursive[i] = 1;
                    break;
                }
                p = events[static_cast<std::size_t>(p)].parentIndex;
            }

            const std::uint64_t nameHash = HashCString(ev.name);
            const std::int64_t dur = ev.endNs >= ev.startNs ? (ev.endNs - ev.startNs) : 0;
            const std::int64_t selfNs = dur > impl_->childDurationScratch[i]
                ? (dur - impl_->childDurationScratch[i]) : 0;
            const double inclMs = static_cast<double>(dur) * 1e-6;
            const double selfMs = static_cast<double>(selfNs) * 1e-6;

            auto it = impl_->flatIndexScratch.find(nameHash);
            if (it == impl_->flatIndexScratch.end())
            {
                const std::size_t idx = dst.flatHotspots.size();
                AggregatedScope entry{};
                entry.name = ev.name;
                entry.category = ev.category;
                entry.inclusiveMs = isRecursive[i] ? 0.0 : inclMs;
                entry.selfMs = selfMs;
                entry.callCount = 1;
                entry.drawCalls = isRecursive[i] ? 0u : ev.drawCalls;
                entry.computeDispatches = isRecursive[i] ? 0u : ev.computeDispatches;
                entry.triangles = isRecursive[i] ? 0u : ev.triangles;
                dst.flatHotspots.push_back(entry);
                impl_->flatIndexScratch.emplace(nameHash, idx);
            }
            else
            {
                auto& entry = dst.flatHotspots[it->second];
                if (!isRecursive[i])
                {
                    entry.inclusiveMs += inclMs;
                    entry.drawCalls += ev.drawCalls;
                    entry.computeDispatches += ev.computeDispatches;
                    entry.triangles += ev.triangles;
                }
                entry.selfMs += selfMs;
                ++entry.callCount;
            }
        }
    };
    updateFlat(dst.events);

    for (auto& entry : dst.flatHotspots)
    {
        auto& rolling = impl_->flatRolling[HashCString(entry.name)];
        if (!rolling.initialized)
        {
            rolling.emaMs = entry.inclusiveMs;
            rolling.peakMs = entry.inclusiveMs;
            rolling.initialized = true;
        }
        else
        {
            rolling.emaMs = rolling.emaMs * 0.90 + entry.inclusiveMs * 0.10;
            rolling.peakMs = (std::max)(rolling.peakMs, entry.inclusiveMs);
        }
        entry.avgInclusiveMs = rolling.emaMs;
        entry.peakInclusiveMs = rolling.peakMs;
    }

    std::sort(dst.flatHotspots.begin(), dst.flatHotspots.end(),
        [](const AggregatedScope& a, const AggregatedScope& b) {
            if (a.selfMs != b.selfMs)
                return a.selfMs > b.selfMs;
            return a.inclusiveMs > b.inclusiveMs;
        });

    impl_->historyHead = (impl_->historyHead + 1) % HistoryCapacity;
    if (impl_->historyCount < HistoryCapacity)
        ++impl_->historyCount;
    ++impl_->totalFramesCaptured;

    RecomputeSummary();
}

void Profiler::RecomputeSummary()
{
    ProfilerSummary s{};
    s.totalFramesCaptured = impl_->totalFramesCaptured;
    if (impl_->historyCount == 0)
    {
        impl_->summary = s;
        return;
    }

    const std::size_t window = (std::min)(impl_->historyCount, std::size_t{120});
    impl_->sortTimesScratch.clear();
    impl_->sortTimesScratch.reserve(window);

    double sumMs = 0.0;
    double minMs = 1e30;
    double maxMs = 0.0;

    for (std::size_t i = 0; i < window; ++i)
    {
        const std::size_t idx = (impl_->historyHead + HistoryCapacity - 1 - i) % HistoryCapacity;
        const double ms = impl_->history[idx].frameTimeMs;
        impl_->sortTimesScratch.push_back(ms);
        sumMs += ms;
        minMs = (std::min)(minMs, ms);
        maxMs = (std::max)(maxMs, ms);
    }

    const double latestMs = impl_->sortTimesScratch.front();
    s.emaFrameMs = impl_->summary.totalFramesCaptured == 0
        ? latestMs
        : (impl_->summary.emaFrameMs * 0.90 + latestMs * 0.10);
    s.avgFrameMs = sumMs / static_cast<double>(window);
    s.minFrameMs = minMs;
    s.maxFrameMs = maxMs;
    s.fps = s.avgFrameMs > 1e-6 ? (1000.0 / s.avgFrameMs) : 0.0;

    std::sort(impl_->sortTimesScratch.begin(), impl_->sortTimesScratch.end());
    const std::size_t p95Idx = static_cast<std::size_t>(std::ceil(window * 0.95)) - 1;
    s.p95FrameMs = impl_->sortTimesScratch[std::min(p95Idx, window - 1)];

    const std::size_t worstCount = (std::max)(std::size_t{1}, (window + 99) / 100);
    double worstSum = 0.0;
    for (std::size_t i = 0; i < worstCount; ++i)
        worstSum += impl_->sortTimesScratch[window - 1 - i];
    const double worstAvgMs = worstSum / static_cast<double>(worstCount);
    s.onePercentLowFps = worstAvgMs > 1e-6 ? (1000.0 / worstAvgMs) : 0.0;

    impl_->summary = s;
}

std::size_t Profiler::HistoryCount() const
{
    return impl_->historyCount;
}

const FrameSnapshot* Profiler::LatestFrame() const
{
    if (impl_->historyCount == 0)
        return nullptr;
    const std::size_t idx = (impl_->historyHead + HistoryCapacity - 1) % HistoryCapacity;
    return &impl_->history[idx];
}

const FrameSnapshot* Profiler::HistoryFrame(std::size_t ageFromOldest) const
{
    if (ageFromOldest >= impl_->historyCount)
        return nullptr;
    const std::size_t oldest =
        (impl_->historyHead + HistoryCapacity - impl_->historyCount) % HistoryCapacity;
    return &impl_->history[(oldest + ageFromOldest) % HistoryCapacity];
}

const FrameSnapshot* Profiler::FindFrameByIndex(std::uint64_t frameIndex) const
{
    for (std::size_t i = 0; i < impl_->historyCount; ++i)
    {
        const FrameSnapshot* snap = HistoryFrame(i);
        if (snap && snap->frameIndex == frameIndex)
            return snap;
    }
    return nullptr;
}

ProfilerSummary Profiler::Summary() const
{
    return impl_->summary;
}

MemoryStats Profiler::GetMemoryStats() const
{
    return impl_->memory;
}

std::vector<std::string> Profiler::FormatSummaryLines(std::size_t topHotspots) const
{
    std::vector<std::string> lines;
    const FrameSnapshot* latest = LatestFrame();
    if (!latest)
    {
        lines.push_back(IsEnabled()
            ? "No profiler frames captured yet."
            : "Profiler is disabled. Use 'prof.Enabled true' or 'stat unit'.");
        return lines;
    }

    const ProfilerSummary s = Summary();
    char buf[256];
    std::snprintf(buf, sizeof(buf),
        "Frame #%llu | %.2f ms (avg %.2f, p95 %.2f, %.1f FPS, 1%% low %.1f)",
        static_cast<unsigned long long>(latest->frameIndex),
        latest->frameTimeMs, s.avgFrameMs, s.p95FrameMs, s.fps, s.onePercentLowFps);
    lines.push_back(buf);

    const auto& rs = latest->renderStats;
    std::snprintf(buf, sizeof(buf),
        "Draws: %u (idx %u, non-idx %u, inst %u) | Compute: %u | Passes: %u | Tris: %s | Verts: %s",
        rs.drawCalls, rs.drawIndexedCalls, rs.drawNonIndexedCalls, rs.drawInstancedCalls,
        rs.computeDispatches, rs.renderPasses,
        FormatCountShort(rs.triangles).c_str(), FormatCountShort(rs.vertices).c_str());
    lines.push_back(buf);

    std::snprintf(buf, sizeof(buf),
        "Binds: shader %u, tex %u, pso %u | Uploads: %u (%s B) | UI: %u draws, %s tris",
        rs.shaderBinds, rs.textureBinds, rs.pipelineStateChanges,
        rs.bufferUpdates, FormatCountShort(rs.bufferUploadBytes).c_str(),
        rs.uiDrawCalls, FormatCountShort(rs.uiTriangles).c_str());
    lines.push_back(buf);

    if (impl_->memory.valid)
    {
        std::snprintf(buf, sizeof(buf),
            "Memory: Working %.1f MB | Peak %.1f MB | Private %.1f MB",
            static_cast<double>(impl_->memory.workingSetBytes) / (1024.0 * 1024.0),
            static_cast<double>(impl_->memory.peakWorkingSetBytes) / (1024.0 * 1024.0),
            static_cast<double>(impl_->memory.privateBytes) / (1024.0 * 1024.0));
        lines.push_back(buf);
    }

    const std::size_t count = (std::min)(topHotspots, latest->flatHotspots.size());
    if (count > 0)
    {
        lines.push_back("Top CPU hotspots (self ms / incl ms / calls / draws / tris):");
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto& h = latest->flatHotspots[i];
            std::snprintf(buf, sizeof(buf), "  %-32s  self %6.3f ms  incl %6.3f ms  x%u  d=%u  t=%s",
                h.name ? h.name : "(null)", h.selfMs, h.inclusiveMs,
                h.callCount, h.drawCalls, FormatCountShort(h.triangles).c_str());
            lines.push_back(buf);
        }
    }
    return lines;
}

void RegisterProfilerCVars()
{
    GetProfilerCVars();
    Profiler::Get().MarkCVarsRegistered();
}

} // namespace Aurora
