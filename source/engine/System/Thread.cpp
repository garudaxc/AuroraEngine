#include "Core/stdheader.h"
#include "System/Platform.h"
#include "Core/Log.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace Aurora
{

namespace
{

class ThreadLockStd : public ILock
{
public:
	void Lock() override
	{
		m_mutex.lock();
	}

	void Unlock() override
	{
		m_mutex.unlock();
	}

	void Release() override
	{
		delete this;
	}

private:
	std::recursive_mutex m_mutex;
};

class WorkingThreadStd : public IThread
{
public:
	WorkingThreadStd(ITask* initialTask, void* initialParam, bool bAutoFinish);
	~WorkingThreadStd() override;

	EThreadState GetState() const override;
	void AddTask(ITask* task, void* param) override;
	uint GetNumTask() const override;
	void FinishAllTasks(int timeout) override;
	void Release() override;

private:
	void Run();

	mutable std::mutex m_mutex;
	std::condition_variable m_cond;
	std::condition_variable m_finishedCond;
	std::deque<std::pair<ITask*, void*>> m_tasks;
	bool m_bAutoFinish = false;
	bool m_bStopping = false;
	bool m_bBusy = false;
	bool m_bFinished = false;
	std::thread m_thread;
};

WorkingThreadStd::WorkingThreadStd(ITask* initialTask, void* initialParam, bool bAutoFinish)
	: m_bAutoFinish(bAutoFinish)
{
	if (initialTask != nullptr)
	{
		m_tasks.emplace_back(initialTask, initialParam);
	}
	m_thread = std::thread(&WorkingThreadStd::Run, this);
}

WorkingThreadStd::~WorkingThreadStd()
{
	FinishAllTasks(0);
}

void WorkingThreadStd::Run()
{
	for (;;)
	{
		std::pair<ITask*, void*> task{nullptr, nullptr};
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_cond.wait(lock, [this]() {
				return !m_tasks.empty() || m_bStopping || m_bAutoFinish;
			});

			if (m_tasks.empty())
			{
				// Exit cleanly when auto-finish has drained the queue or FinishAllTasks was requested.
				m_bFinished = true;
				m_finishedCond.notify_all();
				return;
			}

			task = m_tasks.front();
			m_tasks.pop_front();
			m_bBusy = true;
		}

		if (task.first != nullptr)
		{
			task.first->Run(task.second);
		}

		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_bBusy = false;
		}
	}
}

EThreadState WorkingThreadStd::GetState() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_bFinished)
	{
		return TS_FINISHED;
	}
	if (!m_tasks.empty() || m_bBusy)
	{
		return TS_RUNNING;
	}
	return TS_APPENDDING;
}

void WorkingThreadStd::AddTask(ITask* task, void* param)
{
	if (task == nullptr)
	{
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_bStopping || m_bFinished)
		{
			return;
		}
		m_tasks.emplace_back(task, param);
	}
	m_cond.notify_one();
}

uint WorkingThreadStd::GetNumTask() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return static_cast<uint>(m_tasks.size());
}

void WorkingThreadStd::FinishAllTasks(int timeout)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_bStopping = true;
	}
	m_cond.notify_all();

	if (!m_thread.joinable())
	{
		return;
	}

	if (timeout > 0)
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		if (!m_finishedCond.wait_for(lock, std::chrono::milliseconds(timeout), [this]() { return m_bFinished; }))
		{
			return;
		}
	}

	m_thread.join();
}

void WorkingThreadStd::Release()
{
	FinishAllTasks(0);
	delete this;
}

}  // namespace

IThread* CreateThread(ITask* task, void* param, bool bAutoFinish)
{
	if (task == nullptr && bAutoFinish && GLog != nullptr)
	{
		GLog->Error("Thread with no task will terminate immediately");
	}

	return new WorkingThreadStd(task, param, bAutoFinish);
}

ILock* CreateThreadLock()
{
	return new ThreadLockStd();
}

}  // namespace Aurora
