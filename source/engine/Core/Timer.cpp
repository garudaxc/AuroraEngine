#include "Core/stdheader.h"
#include "Core/Timer.h"

#include <chrono>

namespace Aurora
{

namespace
{
std::int64_t SteadyNowNs()
{
	const auto now = std::chrono::steady_clock::now().time_since_epoch();
	return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}
}  // namespace

Timer::Timer(void)
{
	Reset();
}

Timer::~Timer(void)
{
}

void Timer::Reset()
{
	const std::int64_t nowNs = SteadyNowNs();
	m_nBaseTimeNs = nowNs;
	m_nLastElapsedTimeNs = nowNs;
	m_nStopTimeNs = 0;
	m_bStopped = false;
}

void Timer::Start()
{
	if (m_bStopped)
	{
		const std::int64_t nowNs = SteadyNowNs();
		m_nBaseTimeNs += (nowNs - m_nStopTimeNs);
		m_nLastElapsedTimeNs = nowNs;
		m_nStopTimeNs = 0;
		m_bStopped = false;
	}
}

void Timer::Stop()
{
	if (!m_bStopped)
	{
		const std::int64_t nowNs = SteadyNowNs();
		m_nStopTimeNs = nowNs;
		m_nLastElapsedTimeNs = nowNs;
		m_bStopped = true;
	}
}

float Timer::GetTime()
{
	const std::int64_t curNs = GetAdjustedCurrentTimeNs();
	const double seconds = static_cast<double>(curNs - m_nBaseTimeNs) * 1e-9;
	return seconds > 0.0 ? static_cast<float>(seconds) : 0.0f;
}

float Timer::GetElapsedTime()
{
	const std::int64_t curNs = GetAdjustedCurrentTimeNs();
	const double seconds = static_cast<double>(curNs - m_nLastElapsedTimeNs) * 1e-9;
	m_nLastElapsedTimeNs = curNs;
	return seconds > 0.0 ? static_cast<float>(seconds) : 0.0f;
}

std::int64_t Timer::GetAdjustedCurrentTimeNs() const
{
	return m_bStopped ? m_nStopTimeNs : SteadyNowNs();
}

bool Timer::IsStopped()
{
	return m_bStopped;
}

}  // namespace Aurora
