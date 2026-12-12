#ifndef GATIMER_H
#define GATIMER_H

#include <cstdint>

namespace Aurora
{

class Timer
{
public:
	Timer(void);
	~Timer(void);

	void			Reset();				// reset and start, call to start first time
	void			Start();
	void			Stop();
	float			GetTime();				// get time from last reset call
	float			GetElapsedTime();		// get time from last GetElapsedTime call
	bool			IsStopped();

private:
	std::int64_t	GetAdjustedCurrentTimeNs() const;

	std::int64_t	m_nBaseTimeNs = 0;
	std::int64_t	m_nLastElapsedTimeNs = 0;
	std::int64_t	m_nStopTimeNs = 0;
	bool			m_bStopped = false;
};

}  // namespace Aurora

#endif
