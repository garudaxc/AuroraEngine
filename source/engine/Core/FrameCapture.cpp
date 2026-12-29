#include "Core/FrameCapture.h"
#include "Core/AgentServer.h"
#include "Core/Profiler.h"
#include "Core/SimulationControl.h"
#include "Render/Renderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

namespace Aurora
{
namespace
{
using nlohmann::json;
using U64 = std::uint64_t;
struct Span
{
    char label[56]{};
    double ms = 0;
    std::uint32_t submit = 0, threadId = 0;
    U64 offset = 0;
};
struct Bucket { char label[40]{}; unsigned binds = 0; };
struct Record
{
    U64 host = 0, simulation = 0, profiler = 0, start = 0;
    U64 request = 0, generation = 0, resolved = 0;
    unsigned localLights = 0, maskWords = 0;
    bool pretransformed = false, reused = false;
    char kind[16]{}, present[20]{};
    double wall = 0, gpu = -1;
    const char* status = "missing";
    std::array<U64, 24> queries{}; // Includes split intervals for linear HDR passes.
    unsigned queryCount = 0;
    std::array<Span, 128> passes{};
    std::array<Span, 80> cpu{};
    std::array<Bucket, 24> buckets{};
    unsigned passCount = 0, cpuCount = 0, bucketCount = 0;
    unsigned gpuDropped = 0, cpuDropped = 0, materialDropped = 0;
    RenderStats stats;
};

struct Capture
{
    U64 id = 0;
    bool detailed = false, running = false;
    unsigned warmup = 0, used = 0, pollFrom = 0;
    std::vector<Record> frames;
};
thread_local Capture capture;
thread_local Record* current = nullptr;
thread_local U64 hostSerial = 0;

template<std::size_t N>
void Copy(char (&dst)[N], const char* src) noexcept
{
    if (!src) src = "unknown";
    const auto size = (std::min)(N - 1, std::strlen(src));
    std::memcpy(dst, src, size);
    dst[size] = 0;
}

// Poll the actual view tokens, including the last frame after Present. The
// legacy profiler may publish an older result or none at all on this frame.
void Resolve()
{
    for (unsigned i = capture.pollFrom; i < capture.used; ++i)
    {
        auto& r = capture.frames[i];
        if (r.queryCount)
        {
            double total = 0;
            bool ready = true;
            if (!GRenderDevice || r.generation != GRenderDevice->GetDeviceGeneration())
                r.status = "device_changed";
            else
            {
                unsigned j = 0;
                for (; j < r.queryCount; ++j)
                {
                    double ms = -1;
                    if (!GRenderDevice->TryGpuInterval(r.queries[j], ms))
                    {
                        ready = false;
                        break;
                    }
                    if (ms < 0 || !std::isfinite(ms))
                    {
                        r.status = "invalid";
                        break;
                    }
                    total += ms;
                }
                if (j == r.queryCount)
                {
                    r.gpu = total;
                    r.status = "ready";
                    r.resolved = hostSerial;
                }
            }
            if (ready) r.queryCount = 0;
        }
        if (!r.queryCount && capture.pollFrom == i) ++capture.pollFrom;
    }
}

json Serialize(const Record& r)
{
    json item = {
        {"host_frame_id", r.host}, {"profiler_frame_index", r.profiler}, {"simulation_frame_before", r.simulation},
        {"clusters", {{"local_count", r.localLights}, {"mask_words", r.maskWords},
                      {"pretransformed", r.pretransformed}, {"reused", r.reused}}},
        {"request_id", r.request}, {"device_generation", r.generation}, {"kind", r.kind},
        {"steady_start_ns", r.start}, {"frame_time_ms", r.wall}, {"present", r.present},
        {"gpu_status", r.status}, {"scene_gpu_ms", r.gpu >= 0 ? json(r.gpu) : json(nullptr)},
        {"resolved_at_frame", r.resolved ? json(r.resolved) : json(nullptr)},
        {"draw_calls", r.stats.drawCalls}, {"indirect_draws", r.stats.drawIndirectCalls},
        {"triangles", r.stats.triangles}, {"texture_binds", r.stats.textureBinds},
        {"compute_dispatches", r.stats.computeDispatches}, {"render_passes", r.stats.renderPasses},
        {"gpu_dropped", r.gpuDropped}, {"cpu_dropped", r.cpuDropped}, {"material_dropped", r.materialDropped}
    };
    auto& passes = item["passes"] = json::array();
    for (unsigned i = 0; i < r.passCount; ++i)
    {
        const auto& p = r.passes[i];
        passes.push_back({{"name", p.label}, {"submit", p.submit}, {"ordinal", i},
                          {"ms", p.ms >= 0 && std::isfinite(p.ms) ? json(p.ms) : json(nullptr)}});
    }
    auto& cpu = item["cpu"] = json::array();
    for (unsigned i = 0; i < r.cpuCount; ++i)
    {
        const auto& s = r.cpu[i];
        cpu.push_back({{"name", s.label}, {"thread_id", s.threadId}, {"start_ns", s.offset}, {"ms", s.ms}});
    }
    auto& materials = item["material_bindings"] = json::object();
    for (unsigned i = 0; i < r.bucketCount; ++i)
        materials[r.buckets[i].label] = r.buckets[i].binds;
    return item;
}

json Summary()
{
    unsigned valid = 0, pending = 0, dropped = 0, physical = 0;
    for (unsigned i = 0; i < capture.used; ++i)
    {
        const auto& r = capture.frames[i];
        valid += r.gpu >= 0;
        pending += r.queryCount != 0;
        dropped += r.gpuDropped;
        physical += r.passCount != 0;
    }
    return {{"version", 1}, {"capture_id", capture.id}, {"mode", capture.detailed ? "passes" : "frame"},
        {"running", capture.running}, {"warmup_remaining", capture.warmup}, {"requested", capture.frames.size()},
        {"count", capture.used}, {"gpu_valid", valid}, {"pending", pending}, {"gpu_dropped", dropped},
        {"frames_with_passes", physical}};
}

bool InRange(const json& params, const char* key, unsigned low, unsigned high)
{
    if (!params.contains(key)) return true;
    const auto& value = params.at(key);
    return value.is_number_integer() && value >= low && value <= high;
}
}

bool FrameCapture::Active() noexcept { return current != nullptr; }
bool FrameCapture::Passes() noexcept { return current && capture.detailed; }
std::uint64_t FrameCapture::NowNs() noexcept
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
void FrameCapture::Clusters(unsigned lights, unsigned words, bool pretransformed, bool reused) noexcept
{
    if (!current) return;
    current->localLights = lights;
    current->maskWords = words;
    current->pretransformed = pretransformed;
    current->reused = reused;
}
void FrameCapture::Begin(U64 startNs)
{
    current = nullptr;
    ++hostSerial;
    if (!capture.running)
    {
        // Backends with asynchronous queries may finish the tail after
        // sampling stops. Retire those tokens before the ring wraps.
        if (capture.pollFrom < capture.used) Resolve();
        return;
    }
    current = &capture.frames[capture.used];
    current->host = hostSerial;
    current->start = startNs;
    auto& sim = SimulationControl::Get();
    current->simulation = sim.FrameIndex();
    Kind(sim.IsPaused() ? "step" : "realtime");
    Present("unknown");
}
void FrameCapture::End(const FrameSnapshot& frame)
{
    if (!current) return;
    auto& r = *current;
    current = nullptr;
    if (capture.warmup)
    {
        --capture.warmup;
        r = {};
        return;
    }
    r.profiler = frame.frameIndex;
    r.wall = frame.frameTimeMs;
    r.stats = frame.renderStats;
    r.cpuDropped += frame.droppedEvents;
    for (const auto& event : frame.events)
    {
        if (!event.name || (event.depth > 3 &&
            std::strncmp(event.name, "SceneDynamicRenderer::", 22) != 0)) continue;
        if (r.cpuCount == r.cpu.size()) { ++r.cpuDropped; continue; }
        auto& s = r.cpu[r.cpuCount++];
        Copy(s.label, event.name);
        s.threadId = event.threadId;
        s.offset = event.startNs;
        s.ms = (event.endNs - event.startNs) * 1e-6;
    }
    if (++capture.used == capture.frames.size()) capture.running = false;
    Resolve();
}
void FrameCapture::Cancel()
{
    current = nullptr;
    capture.running = false;
}
void FrameCapture::Kind(const char* name) noexcept { if (current) Copy(current->kind, name); }
void FrameCapture::Present(const char* status) noexcept { if (current) Copy(current->present, status); }
void FrameCapture::Cpu(const char* name, U64 beginNs) noexcept
{
    if (!current || !beginNs) return;
    if (current->cpuCount == current->cpu.size()) { ++current->cpuDropped; return; }
    auto& s = current->cpu[current->cpuCount++];
    s.ms = (NowNs() - beginNs) * 1e-6;
    s.offset = beginNs > current->start ? beginNs - current->start : 0;
    Copy(s.label, name);
}
void FrameCapture::Gpu(const char* name, double ms, std::uint32_t submitId) noexcept
{
    if (!Passes()) return;
    if (current->passCount == current->passes.size()) { ++current->gpuDropped; return; }
    auto& s = current->passes[current->passCount++];
    s.ms = ms;
    s.submit = submitId;
    Copy(s.label, name);
}
void FrameCapture::GpuDropped(std::uint32_t n) noexcept { if (current) current->gpuDropped += n; }
void FrameCapture::Material(const char* name) noexcept
{
    if (!Passes() || !name) return;
    for (unsigned i = 0; i < current->bucketCount; ++i)
    {
        auto& b = current->buckets[i];
        if (!std::strcmp(b.label, name)) { ++b.binds; return; }
    }
    if (current->bucketCount == current->buckets.size()) { ++current->materialDropped; return; }
    auto& b = current->buckets[current->bucketCount++];
    Copy(b.label, name);
    b.binds = 1;
}
void FrameCapture::View(U64 request, U64 generation, const U64* ids, unsigned count) noexcept
{
    if (!current) return;
    auto& r = *current;
    if (std::strcmp(r.status, "missing") != 0)
    {
        r.queryCount = 0;
        r.status = "multiple_views";
        return;
    }
    r.request = request;
    r.generation = generation;
    if (!count || count > r.queries.size() || !ids)
    {
        r.status = "unavailable";
        return;
    }
    r.status = "pending";
    std::copy_n(ids, count, r.queries.begin());
    r.queryCount = count;
}


void FrameCapture::Register(AgentServer& server)
{
    server.RegisterCommand({"profiler.capture.start", "profiler",
        "Start a bounded main-thread capture. Requires an enabled, unpaused profiler.",
        R"({"type":"object","properties":{"frames":{"type":"integer","minimum":1,"maximum":256},"warmup":{"type":"integer","minimum":0,"maximum":120},"mode":{"type":"string","enum":["frame","passes"]}}})"_schema,
        AgentPermission::RuntimeMutate, false},
        [](const json& params, const AgentRequestContext& ctx) {
            if (capture.running) return AgentResponse::Fail("capture_busy", "Stop the current capture first.");
            if (!Profiler::Get().IsEnabled() || Profiler::Get().IsPaused())
                return AgentResponse::Fail("profiler_disabled", "Enable prof.Enabled and resume profiling.");
            if (!InRange(params, "frames", 1, 256) || !InRange(params, "warmup", 0, 120) ||
                (params.contains("mode") && params.at("mode") != "passes" && params.at("mode") != "frame"))
                return AgentResponse::Fail("invalid_params", "Expected 1..256 frames, 0..120 warmup and frame or passes.");
            Capture next;
            next.frames.resize(params.value("frames", 60u));
            next.warmup = params.value("warmup", 0u);
            next.detailed = params.value("mode", "frame") == "passes";
            next.id = capture.id + 1;
            next.running = true;
            capture = std::move(next);
            return AgentResponse::Ok(Summary(), ctx.detail);
        });

    server.RegisterCommand({"profiler.capture.stop", "profiler", "Stop accepting frames without forcing GPU work.",
        R"({"type":"object","properties":{"capture_id":{"type":"integer","minimum":1}},"required":["capture_id"]})"_schema,
        AgentPermission::RuntimeMutate, false},
        [](const json& params, const AgentRequestContext& ctx) {
            if (!capture.id || !params.contains("capture_id") || params.at("capture_id") != capture.id)
                return AgentResponse::Fail("stale_capture", "Unknown capture ID.");
            Cancel();
            Resolve();
            return AgentResponse::Ok(Summary(), ctx.detail);
        });

    server.RegisterCommand({"profiler.capture.read", "profiler",
        "Read capture coverage or a page of ordered frame records, without advancing simulation.",
        R"({"type":"object","properties":{"capture_id":{"type":"integer","minimum":1},"offset":{"type":"integer","minimum":0,"maximum":256},"limit":{"type":"integer","minimum":1,"maximum":16}},"required":["capture_id"]})"_schema,
        AgentPermission::ReadOnly, true},
        [](const json& params, const AgentRequestContext& ctx) {
            if (!capture.id || !params.contains("capture_id") || params.at("capture_id") != capture.id)
                return AgentResponse::Fail("stale_capture", "Unknown capture ID.");
            if (!InRange(params, "offset", 0, 256) || !InRange(params, "limit", 1, 16))
                return AgentResponse::Fail("invalid_params", "Invalid page range.");
            Resolve();
            auto data = Summary();
            if (ctx.detail != AgentDetailLevel::Full)
                return AgentResponse::Ok(std::move(data), ctx.detail, capture.used > 0,
                    capture.used ? std::vector<std::string>{"frames"} : std::vector<std::string>{});
            const unsigned start = params.value("offset", 0u);
            const unsigned end = (std::min)(start + params.value("limit", 8u), capture.used);
            auto& frames = data["frames"] = json::array();
            for (unsigned i = start; i < end; ++i) frames.push_back(Serialize(capture.frames[i]));
            const bool more = end < capture.used;
            data["next_offset"] = more ? json(end) : json(nullptr);
            return AgentResponse::Ok(std::move(data), ctx.detail, more,
                more ? std::vector<std::string>{"frames_remaining"} : std::vector<std::string>{});
        });
}
} // namespace Aurora
