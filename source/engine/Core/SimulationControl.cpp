#include "Core/SimulationControl.h"
#include "Core/Log.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{
constexpr float DefaultStepDt = 1.0f / 60.0f;
constexpr float MaxTimeScale = 16.0f;
} // namespace

SimulationControl& SimulationControl::Get()
{
    static SimulationControl instance;
    return instance;
}

void SimulationControl::Reset()
{
    mode_ = SimulationMode::Realtime;
    frameIndex_ = 0;
    totalSimTime_ = 0.0;
    fixedDt_ = 0.0f;
    timeScale_ = 1.0f;
    randomSeed_ = 0;
    if (GLog)
        GLog->SetCurrentFrame(0);
}

void SimulationControl::Pause()
{
    mode_ = SimulationMode::Paused;
}

void SimulationControl::Resume()
{
    mode_ = SimulationMode::Realtime;
}

bool SimulationControl::IsPaused() const
{
    return mode_ == SimulationMode::Paused;
}

void SimulationControl::SetFixedDt(float dt)
{
    fixedDt_ = (std::isfinite(dt) && dt > 0.0f) ? dt : 0.0f;
}

float SimulationControl::FixedDt() const
{
    return fixedDt_;
}

void SimulationControl::SetTimeScale(float scale)
{
    if (!std::isfinite(scale))
        return;
    timeScale_ = std::clamp(scale, 0.0f, MaxTimeScale);
}

float SimulationControl::TimeScale() const
{
    return timeScale_;
}

void SimulationControl::SetRandomSeed(std::uint32_t seed)
{
    randomSeed_ = seed;
}

std::uint32_t SimulationControl::RandomSeed() const
{
    return randomSeed_;
}

bool SimulationControl::TryAdvanceRealtimeFrame(float rawElapsedSeconds, float& outDt)
{
    if (mode_ == SimulationMode::Paused)
    {
        outDt = 0.0f;
        return false;
    }

    const float baseDt = fixedDt_ > 0.0f
        ? fixedDt_
        : ((std::isfinite(rawElapsedSeconds) && rawElapsedSeconds >= 0.0f) ? rawElapsedSeconds : 0.0f);
    outDt = baseDt * timeScale_;
    return true;
}

float SimulationControl::ComputeStepDt(float requestedDt) const
{
    if (std::isfinite(requestedDt) && requestedDt > 0.0f)
        return requestedDt;
    if (fixedDt_ > 0.0f)
        return fixedDt_;
    return DefaultStepDt;
}

void SimulationControl::RecordAdvancedFrame(float dt)
{
    ++frameIndex_;
    if (std::isfinite(dt) && dt > 0.0f)
        totalSimTime_ += static_cast<double>(dt);
    if (GLog)
        GLog->SetCurrentFrame(frameIndex_);
}

std::uint64_t SimulationControl::FrameIndex() const
{
    return frameIndex_;
}

double SimulationControl::TotalSimTime() const
{
    return totalSimTime_;
}

SimulationSnapshot SimulationControl::Snapshot() const
{
    return SimulationSnapshot{
        mode_,
        frameIndex_,
        totalSimTime_,
        fixedDt_,
        timeScale_,
        randomSeed_,
    };
}

} // namespace Aurora
