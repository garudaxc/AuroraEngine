#pragma once

#include <cstdint>

namespace Aurora
{
class AgentServer;
struct FrameSnapshot;

// All calls, including command dispatch, run on the host's render thread.
// Recording is bounded and does not allocate or submit GPU work.
class FrameCapture
{
public:
    static constexpr unsigned MaxViewIntervals = 16;
    static void Register(AgentServer& server);
    static void Begin(std::uint64_t startNs);
    static void End(const FrameSnapshot& frame);
    static void Cancel();

    static bool Active() noexcept;
    static bool Passes() noexcept;
    static std::uint64_t NowNs() noexcept;
    static void Cpu(const char* name, std::uint64_t beginNs) noexcept;
    static void Gpu(const char* name, double ms, std::uint32_t submitId) noexcept;
    static void GpuDropped(std::uint32_t count) noexcept;
    static void Present(const char* status) noexcept;
    static void Material(const char* bucket) noexcept;
    static void View(std::uint64_t request, std::uint64_t generation,
        const std::uint64_t* queries, unsigned count) noexcept;
    static void Kind(const char* kind) noexcept;
    static void Clusters(unsigned lights, unsigned words, bool pretransformed, bool reused) noexcept;
};
} // namespace Aurora
