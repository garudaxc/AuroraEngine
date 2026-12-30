#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#ifndef GA_ENABLE_PROFILER
#define GA_ENABLE_PROFILER 1
#endif

namespace Aurora
{

enum class ProfileCategory : std::uint8_t
{
    Frame = 0,
    Update,
    Animation,
    Skinning,
    Shadow,
    Render,
    PostProcess,
    UI,
    Present,
    Resource,
    General,
    Count
};

const char* ProfileCategoryName(ProfileCategory category);

struct RenderStats
{
    std::uint32_t drawCalls = 0;
    std::uint32_t drawIndexedCalls = 0;
    std::uint32_t drawNonIndexedCalls = 0;
    std::uint32_t drawInstancedCalls = 0;
    std::uint32_t drawIndirectCalls = 0;
    std::uint32_t computeDispatches = 0;
    std::uint32_t renderPasses = 0;
    std::uint64_t triangles = 0;
    std::uint64_t lines = 0;
    std::uint64_t points = 0;
    std::uint64_t vertices = 0;
    std::uint64_t instances = 0;
    std::uint32_t shaderBinds = 0;
    std::uint32_t textureBinds = 0;
    std::uint32_t pipelineStateChanges = 0;
    std::uint32_t bufferUpdates = 0;
    std::uint64_t bufferUploadBytes = 0;
    std::uint32_t uiDrawCalls = 0;
    std::uint64_t uiTriangles = 0;
    std::uint64_t uiVertices = 0;
    std::uint64_t presentQueued = 0;
    std::uint64_t presentSkipped = 0;
    std::uint32_t gpuStageCount = 0;
    std::array<double, 4> gpuStageMs{};
    std::array<const char*, 4> gpuStageNames{};
};

struct ProfileEvent
{
    const char* name = nullptr;
    ProfileCategory category = ProfileCategory::General;
    std::int32_t parentIndex = -1;
    std::uint16_t depth = 0;
    std::uint32_t threadId = 0;
    std::int64_t startNs = 0;
    std::int64_t endNs = 0;
    std::uint32_t drawCalls = 0;
    std::uint32_t computeDispatches = 0;
    std::uint64_t triangles = 0;
};

struct AggregatedScope
{
    const char* name = nullptr;
    ProfileCategory category = ProfileCategory::General;
    std::uint16_t depth = 0;
    std::int32_t parentNode = -1;
    double inclusiveMs = 0.0;
    double selfMs = 0.0;
    double avgInclusiveMs = 0.0;
    double peakInclusiveMs = 0.0;
    std::uint32_t callCount = 0;
    std::uint32_t drawCalls = 0;
    std::uint32_t computeDispatches = 0;
    std::uint64_t triangles = 0;
};

struct MemoryStats
{
    std::uint64_t workingSetBytes = 0;
    std::uint64_t peakWorkingSetBytes = 0;
    std::uint64_t privateBytes = 0;
    bool valid = false;
};

struct FrameSnapshot
{
    std::uint64_t frameIndex = 0;
    double frameTimeMs = 0.0;
    std::array<double, static_cast<std::size_t>(ProfileCategory::Count)> categoryMs{};
    RenderStats renderStats{};
    std::vector<ProfileEvent> events;
    std::vector<AggregatedScope> hierarchyNodes;
    std::vector<AggregatedScope> flatHotspots;
    std::uint32_t droppedEvents = 0;
};

struct ProfilerSummary
{
    double fps = 0.0;
    double emaFrameMs = 0.0;
    double avgFrameMs = 0.0;
    double minFrameMs = 0.0;
    double maxFrameMs = 0.0;
    double p95FrameMs = 0.0;
    double onePercentLowFps = 0.0;
    std::uint64_t totalFramesCaptured = 0;
};

class Profiler
{
public:
    static constexpr std::size_t MaxEventsPerFrame = 4096;
    static constexpr std::size_t HistoryCapacity = 240;

    static Profiler& Get();

    bool IsEnabled() const;
    void SetEnabled(bool enabled);

    bool IsCapturing() const;

    bool IsPaused() const;
    void SetPaused(bool paused);

    void ResetHistory();

    std::int32_t OverlayMode() const;
    void SetOverlayMode(std::int32_t mode);

    float TargetFps() const;
    void SetTargetFps(float fps);

    void BeginFrame();
    void EndFrame();

    std::int32_t BeginScope(const char* name, ProfileCategory category);
    void EndScope(std::int32_t eventIndex);

    void RecordDrawCall(std::int8_t primType, std::uint32_t indexCount, std::uint32_t instanceCount,
        bool indexed, bool instanced);
    void RecordIndirectDrawCall();
    void RecordComputeDispatch(std::uint32_t count = 1);
    void RecordRenderPass(std::uint32_t count = 1);
    void RecordShaderBind(std::uint32_t count = 1);
    void RecordTextureBind(std::uint32_t count = 1);
    void RecordPipelineStateChange(std::uint32_t count = 1);
    void RecordBufferUpdate(std::size_t byteSize);
    void RecordUiDrawStats(std::uint32_t drawCalls, std::uint64_t triangles, std::uint64_t vertices);
    void SetPresentationStats(std::uint64_t queued, std::uint64_t skipped);
    void SetGpuStageTimes(const char* const* names, const double* ms, std::uint32_t count);

    std::size_t HistoryCount() const;
    const FrameSnapshot* LatestFrame() const;
    const FrameSnapshot* HistoryFrame(std::size_t ageFromOldest) const;
    const FrameSnapshot* FindFrameByIndex(std::uint64_t frameIndex) const;
    ProfilerSummary Summary() const;
    MemoryStats GetMemoryStats() const;
    std::vector<std::string> FormatSummaryLines(std::size_t topHotspots = 10) const;

    void MarkCVarsRegistered();

private:
    Profiler();

    void SyncFromCVars();
    void SampleMemoryIfDue(std::int64_t nowNs);
    void AggregateAndPublish(double frameTimeMs);
    void RecomputeSummary();

    struct Impl;
    Impl* impl_ = nullptr;
};

class ScopedProfileEvent
{
public:
    ScopedProfileEvent(const char* name, ProfileCategory category)
    {
#if GA_ENABLE_PROFILER
        Profiler& profiler = Profiler::Get();
        if (profiler.IsCapturing())
            eventIndex_ = profiler.BeginScope(name, category);
#else
        (void)name;
        (void)category;
#endif
    }

    ~ScopedProfileEvent()
    {
#if GA_ENABLE_PROFILER
        if (eventIndex_ >= 0)
            Profiler::Get().EndScope(eventIndex_);
#endif
    }

    ScopedProfileEvent(const ScopedProfileEvent&) = delete;
    ScopedProfileEvent& operator=(const ScopedProfileEvent&) = delete;

private:
#if GA_ENABLE_PROFILER
    std::int32_t eventIndex_ = -1;
#endif
};

void RegisterProfilerCVars();

} // namespace Aurora

#define GA_PROFILE_CONCAT_IMPL(a, b) a##b
#define GA_PROFILE_CONCAT(a, b) GA_PROFILE_CONCAT_IMPL(a, b)

#if GA_ENABLE_PROFILER
#define GA_PROFILE_SCOPE(name) \
    ::Aurora::ScopedProfileEvent GA_PROFILE_CONCAT(_gaProf_, __LINE__)(name, ::Aurora::ProfileCategory::General)
#define GA_PROFILE_SCOPE_CAT(name, cat) \
    ::Aurora::ScopedProfileEvent GA_PROFILE_CONCAT(_gaProf_, __LINE__)(name, cat)
#define GA_PROFILE_FUNCTION() GA_PROFILE_SCOPE(__func__)
#define GA_PROFILE_FUNCTION_CAT(cat) GA_PROFILE_SCOPE_CAT(__func__, cat)
#else
#define GA_PROFILE_SCOPE(name) ((void)0)
#define GA_PROFILE_SCOPE_CAT(name, cat) ((void)0)
#define GA_PROFILE_FUNCTION() ((void)0)
#define GA_PROFILE_FUNCTION_CAT(cat) ((void)0)
#endif
