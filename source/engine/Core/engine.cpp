#include "Core/stdheader.h"
#include "Core/Engine.h"
#include "Render/Renderer.h"
#include "Core/Log.h"
#include "Core/Timer.h"
#include "Resource/ResourceManager.h"
#include "Scene/Input.h"
#include "Core/Engine.h"
#include "Resource/Material.h"
#include "Resource/MaterialInstance.h"
#include "Resource/MaterialSystem.h"
#include "Resource/Texture.h"
#include "Core/Config.h"
#include "System/dirent.h"
#include "Scene/Mesh.h"
#include "Render/Gui.h"
#include "System/Util.h"
#include "Core/Application.h"



namespace Aurora
{
	const char* ENGINE_NAME = "Aurora Engine";
	const char* ENGINE_VERSION = "0.1";

	static Engine* GEngine;
	
	IRenderDevice* GRenderDevice = nullptr;
	RendererType GActiveRendererType = RendererType::OpenGL;

	Engine* GetEngine()
	{
		return GEngine;
	}

	Engine* Engine::Create()
	{
		GEngine = new Engine();
		return GEngine;
	}


	Engine::Engine():m_fps(60.f)
	{
		m_pTimer = nullptr;
		m_pRenderer = nullptr;
		m_pResourceManager = nullptr;
	}

	Engine::~Engine()
	{
		Destroy();
		GEngine = nullptr;
	}

	bool IRenderDevice::Initialized()
	{
		return  GRenderDevice != nullptr;
	}

	
	bool Engine::Init(CScreen* InScreen)
	{
		Config::Initialize();

		GLog->Initialize();
		mPlatformInitialized = true;

		ParseCommandLine(mCommandLine);

		if (!mRendererTypeFromCommandLine)
		{
			Application* app = Aurora::Application::GetCurrentApplication();
			if (app != nullptr)
			{
				mRendererType = app->GetPreferredRendererType();
			}
		}

		InitPlatform();

		m_pRenderer = IRenderDevice::CreateDevice(mRendererType, InScreen);
		if (!m_pRenderer)
		{
			GLog->Error("Engine initialization failed: renderer creation failed.");
			return false;
		}

		m_pTimer = new Timer();

		m_pResourceManager = new ResourceManager();
		m_pResourceManager->Init();

		GTextureManager.Initialize();

		GMeshManager.Initialize();

		GMaterialTemplateManager.Initialize();

		GMaterialInstanceManager.Initialize();

		GShaderManager.Initialize();
		MaterialSystem::Initialize();

		m_pTimer->Reset();

		GuiInit(InScreen);
		return true;
	}


	void Engine::Destroy()
	{
		if (m_pResourceManager)
		{
			GuiCleanup();
			GMaterialInstanceManager.Finalize();
			MaterialSystem::Shutdown();
			GMaterialTemplateManager.Finalize();
			GMeshManager.Finalize();
			GTextureManager.Finalize();
			m_pResourceManager->CleanUp();
			delete m_pResourceManager;
			m_pResourceManager = nullptr;
		}

		if (m_pRenderer)
		{
			m_pRenderer->Shutdown();
			m_pRenderer = nullptr;
			GRenderDevice = nullptr;
		}

		delete m_pTimer;
		m_pTimer = nullptr;
		if (mPlatformInitialized)
		{
			GLog->Finalize();
			Config::Finalize();
			mPlatformInitialized = false;
		}
	}

	// create all device object
	void Engine::ResetDevice()
	{
		GetResourceManager()->OnResetDevice();

		uint width, height;
		GetRenderer()->GetFrameBufferSize(width, height);
	}

	void Engine::LostDevice()
	{
		GetResourceManager()->OnLostDevice();
	}

	bool Engine::RenderOneFrame(float elapsedTime)
	{
		mFrameTime += elapsedTime;
		++mFrameCount;
		if (mFrameTime > 1.0f)
		{
			m_fps = static_cast<float>(mFrameCount) / mFrameTime;
			mFrameCount = 0;
			mFrameTime = 0.0f;
		}

		GuiRender();
		return m_pRenderer->Present();
	}

	bool Engine::ResizeFrameBuffer(uint width, uint height)
	{
		return m_pRenderer->ResizeFrameBuffer(width, height);
	}

	int Engine::IssuePickupTest(int x, int y, int windowSize)
	{
		(void)x;
		(void)y;
		(void)windowSize;
		if (GLog != nullptr)
		{
			GLog->Warning("IssuePickupTest: occlusion picking is not implemented.");
		}
		return -1;
	}
	
	void Engine::ParseCommandLine(const String& cmd)
	{
		GLog->Info("command line : %s", cmd.c_str());

		Array<String> tokens;
		int numTokens = Util::SplitString(cmd, ' ', tokens);
		for (int Index = 0; Index < numTokens; ++Index)
		{
			if (tokens[Index] == "-renderer")
			{
				mRendererTypeFromCommandLine = true;
				++Index;
				RendererType type = DirectX11;
				if (Index < numTokens && tokens[Index] == "opengl")
				{
					type = OpenGL;
				}
				mRendererType = type;
			}
		}

		
	}



}