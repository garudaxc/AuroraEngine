#pragma once


#include "Core/stdheader.h"
#include <filesystem>

namespace Aurora
{

	void InitPlatform();
	std::filesystem::path GetExecutableDirectory();

	
	class ILock
	{
	public:
		virtual ~ILock() = default;
		virtual void Lock() = 0;
		virtual void Unlock() = 0;
		virtual void Release() = 0;
	};

	template<class LockType>
	class ScopedLock 
	{
	public:

		ScopedLock(LockType* pLock):m_pLock(pLock)
		{
			m_pLock->Lock();
		}

		~ScopedLock()
		{
			m_pLock->Unlock();
		}

	private:
		LockType* m_pLock;
	};

	typedef ScopedLock<ILock> LockObject;


	class ITask
	{
	public:
		virtual ~ITask() = default;
		virtual void Run(void* param) = 0;
	};

	enum EThreadState
	{
		TS_RUNNING,
		TS_APPENDDING,
		TS_FINISHED,
	};

	// 
	class IThread
	{
	public:
		virtual ~IThread() = default;
		virtual EThreadState GetState() const = 0;

		virtual void AddTask(ITask* task, void* param) = 0;

		virtual uint GetNumTask() const = 0;

		virtual void FinishAllTasks(int timeout) = 0;

		virtual void Release() = 0;
	};

	ILock* CreateThreadLock();

	IThread* CreateThread(ITask* task, void* param, bool bAutoFinish);



	class CScreen
	{
	public:
		RectSize GetSize() const
		{
			return  mScreenSize;
		}
		
		RectSize mScreenSize;
	};

	class CPlatform
	{
	public:
		enum PlatformType
		{
			WINDOWS,
			// 不可命名为 ANDROID：NDK 编译会定义宏 ANDROID=1，导致枚举项被预处理破坏
			AndroidOs,
			HarmonyOs,
		};

		static CScreen*	MainScreen;

		String GetWorkingPath() const;
		String GetInternalDataPath() const;
		String GetCachePath() const;
		void SetAppPaths(const String& internalDataPath, const String& cachePath);
		
		bool IsFileExist(const String& pathName) const;

		Array<String> ListFile(const String& InPath, const String& InFilter = "") const;

		String GetShaderFilePath() const;
	};

	extern CPlatform* GPlatform;


}