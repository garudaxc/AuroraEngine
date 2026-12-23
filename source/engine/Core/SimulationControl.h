#pragma once

#include <cstdint>

namespace Aurora
{

enum class SimulationMode : std::uint8_t
{
    Realtime = 0,
    Paused = 1,
};

struct SimulationSnapshot
{
    SimulationMode mode = SimulationMode::Realtime;
    std::uint64_t frameIndex = 0;
    double totalSimTime = 0.0;
    float fixedDt = 0.0f;
    float timeScale = 1.0f;
    std::uint32_t randomSeed = 0;
};

class SimulationControl
{
public:
    static SimulationControl& Get();

    void Reset();
    void Pause();
    void Resume();
    bool IsPaused() const;

    void SetFixedDt(float dt);
    float FixedDt() const;

    void SetTimeScale(float scale);
    float TimeScale() const;

    void SetRandomSeed(std::uint32_t seed);
    std::uint32_t RandomSeed() const;

    // Called by the main loop each frame. Returns false when Paused; otherwise fills outDt.
    bool TryAdvanceRealtimeFrame(float rawElapsedSeconds, float& outDt);

    // Computes dt for an explicit step (e.g. sim.step), independent of Paused state.
    float ComputeStepDt(float requestedDt) const;
    void RecordAdvancedFrame(float dt);

    std::uint64_t FrameIndex() const;
    double TotalSimTime() const;
    SimulationSnapshot Snapshot() const;

private:
    SimulationControl() = default;

    SimulationMode mode_ = SimulationMode::Realtime;
    std::uint64_t frameIndex_ = 0;
    double totalSimTime_ = 0.0;
    float fixedDt_ = 0.0f;
    float timeScale_ = 1.0f;
    std::uint32_t randomSeed_ = 0;
};

} // namespace Aurora
