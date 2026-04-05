#include "Core/stdheader.h"
#include "Core/Config.h"
#include "System/Platform.h"
#include "Core/Log.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fnmatch.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Aurora
{

void InitPlatform()
{
    Config::Initialize();
    GLog->Info("InitPlatform: Android");
}

static CPlatform _GPlatform;
CPlatform* GPlatform = &_GPlatform;

CScreen* CPlatform::MainScreen = nullptr;

String CPlatform::GetWorkingPath() const
{
    return ".";
}

bool CPlatform::IsFileExist(const String& pathName) const
{
    return access(pathName.c_str(), F_OK) == 0;
}

Array<String> CPlatform::ListFile(const String& InPath, const String& InFilter) const
{
    Array<String> result;
    DIR* dir = opendir(InPath.c_str());
    if (dir == nullptr)
    {
        if (GLog)
        {
            GLog->Error("ListFile: opendir failed for %s errno=%d", InPath.c_str(), errno);
        }
        return result;
    }

    const String pattern = InFilter.empty() ? "*" : InFilter;

    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr)
    {
        if (ent->d_name[0] == '.' && (ent->d_name[1] == '\0' || (ent->d_name[1] == '.' && ent->d_name[2] == '\0')))
        {
            continue;
        }

        String full = InPath;
        if (!full.empty() && full.back() != '/')
        {
            full.push_back('/');
        }
        full += ent->d_name;

        struct stat st;
        if (stat(full.c_str(), &st) != 0 || S_ISDIR(st.st_mode))
        {
            continue;
        }

        if (fnmatch(pattern.c_str(), ent->d_name, 0) == 0)
        {
            result.push_back(ent->d_name);
        }
    }

    closedir(dir);
    return result;
}

String CPlatform::GetShaderFilePath() const
{
    return "shaders";
}

class PthreadMutexLock
{
public:
    PthreadMutexLock()
    {
        pthread_mutex_init(&m_mutex, nullptr);
    }

    ~PthreadMutexLock()
    {
        pthread_mutex_destroy(&m_mutex);
    }

    void Lock()
    {
        pthread_mutex_lock(&m_mutex);
    }

    void Unlock()
    {
        pthread_mutex_unlock(&m_mutex);
    }

    pthread_mutex_t* NativeHandle()
    {
        return &m_mutex;
    }

private:
    pthread_mutex_t m_mutex;
};

class WorkingThreadAndroid : public IThread
{
public:
    explicit WorkingThreadAndroid(bool bAutoFinish);
    ~WorkingThreadAndroid();

    EThreadState GetState() const override;
    void AddTask(ITask* task, void* param) override;
    uint GetNumTask() const override;
    void FinishAllTasks(int timeout) override;
    void Release() override;

private:
    static void* ThreadProc(void* param);
    void Run();
    std::pair<ITask*, void*> GetNextTask();

    typedef std::list<std::pair<ITask*, void*>> TaskList;
    TaskList m_Tasks;
    mutable PthreadMutexLock m_TaskListLock;
    pthread_cond_t m_Cond{};
    std::atomic<int> m_nRunning{0};
    pthread_t m_Thread{};
    bool m_ThreadJoined = true;
    bool m_ThreadCreated = false;
    bool m_CondDestroyed = true;
    bool m_bAutoFinish = false;
};

WorkingThreadAndroid::WorkingThreadAndroid(bool bAutoFinish) : m_bAutoFinish(bAutoFinish)
{
    pthread_cond_init(&m_Cond, nullptr);
    m_CondDestroyed = false;
    m_nRunning.store(1);
    m_ThreadJoined = false;
    const int err = pthread_create(&m_Thread, nullptr, &WorkingThreadAndroid::ThreadProc, this);
    if (err != 0)
    {
        m_nRunning.store(0);
        m_ThreadJoined = true;
        if (GLog)
        {
            GLog->Error("pthread_create failed: %d", err);
        }
        pthread_cond_destroy(&m_Cond);
        m_CondDestroyed = true;
    }
    else
    {
        m_ThreadCreated = true;
    }
}

WorkingThreadAndroid::~WorkingThreadAndroid()
{
    FinishAllTasks(0);
}

void* WorkingThreadAndroid::ThreadProc(void* param)
{
    auto* self = static_cast<WorkingThreadAndroid*>(param);
    self->Run();
    return nullptr;
}

std::pair<ITask*, void*> WorkingThreadAndroid::GetNextTask()
{
    ScopedLock<PthreadMutexLock> lock(&m_TaskListLock);
    if (m_Tasks.empty())
    {
        return {nullptr, nullptr};
    }
    std::pair<ITask*, void*> t = m_Tasks.front();
    m_Tasks.pop_front();
    return t;
}

void WorkingThreadAndroid::Run()
{
    while (m_nRunning.load(std::memory_order_acquire) != 0)
    {
        std::pair<ITask*, void*> task = GetNextTask();
        if (task.first != nullptr)
        {
            task.first->Run(task.second);
            continue;
        }

        if (!m_bAutoFinish)
        {
            m_TaskListLock.Lock();
            while (m_Tasks.empty() && m_nRunning.load(std::memory_order_acquire) != 0)
            {
                pthread_cond_wait(&m_Cond, m_TaskListLock.NativeHandle());
            }
            m_TaskListLock.Unlock();
        }
    }
}

EThreadState WorkingThreadAndroid::GetState() const
{
    ScopedLock<PthreadMutexLock> lock(&m_TaskListLock);

    if (m_nRunning.load(std::memory_order_acquire) == 0)
    {
        return TS_FINISHED;
    }

    if (!m_Tasks.empty())
    {
        return TS_RUNNING;
    }

    return TS_APPENDDING;
}

void WorkingThreadAndroid::AddTask(ITask* task, void* param)
{
    m_TaskListLock.Lock();
    m_Tasks.push_back(std::make_pair(task, param));
    pthread_cond_broadcast(&m_Cond);
    m_TaskListLock.Unlock();
}

uint WorkingThreadAndroid::GetNumTask() const
{
    ScopedLock<PthreadMutexLock> lock(&m_TaskListLock);
    return static_cast<uint>(m_Tasks.size());
}

void WorkingThreadAndroid::FinishAllTasks(int timeout)
{
    (void)timeout;
    if (m_ThreadJoined)
    {
        return;
    }

    m_nRunning.store(0, std::memory_order_release);
    pthread_cond_broadcast(&m_Cond);

    if (m_ThreadCreated)
    {
        pthread_join(m_Thread, nullptr);
    }
    m_ThreadJoined = true;

    if (!m_CondDestroyed)
    {
        pthread_cond_destroy(&m_Cond);
        m_CondDestroyed = true;
    }
}

void WorkingThreadAndroid::Release()
{
    FinishAllTasks(0);
    delete this;
}

IThread* CreateThread(ITask* task, void* param, bool bAutoFinish)
{
    if (task == nullptr && bAutoFinish)
    {
        if (GLog)
        {
            GLog->Error("Thread with no task will terminate immediately");
        }
    }

    IThread* pThread = new WorkingThreadAndroid(bAutoFinish);
    if (task != nullptr)
    {
        pThread->AddTask(task, param);
    }

    return pThread;
}

class ThreadLockAndroid : public ILock
{
public:
    void Lock() override
    {
        m_Lock.Lock();
    }

    void Unlock() override
    {
        m_Lock.Unlock();
    }

    void Release() override
    {
        delete this;
    }

private:
    PthreadMutexLock m_Lock;
};

ILock* CreateThreadLock()
{
    return new ThreadLockAndroid();
}

}  // namespace Aurora
