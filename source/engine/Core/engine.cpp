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

	}

	bool IRenderDevice::Initialized()
	{
		return  GRenderDevice != nullptr;
	}

	
	void Engine::Init(CScreen* InScreen)
	{
		Config::Initialize();

		GLog->Initialize();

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

		m_pTimer = new Timer();		
		
		m_pRenderer = IRenderDevice::CreateDevice(mRendererType, InScreen);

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
	}


	void Engine::Destroy()
	{
		GuiCleanup();

		m_pResourceManager->CleanUp();
		delete m_pResourceManager;

		GMaterialInstanceManager.Finalize();
		MaterialSystem::Shutdown();

		GMaterialTemplateManager.Finalize();

		GMeshManager.Finalize();

		GTextureManager.Finalize();

		//delete m_pRenderer;
		//m_pRenderer = nullptr;

		delete m_pTimer;
		
		GLog->Finalize();

		Config::Finalize();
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

	void Engine::RenderOneFrame()
	{
		static float fTimes = 0.0f;
		static uint frames = 0;

		float timeElapsed = GetTimer()->GetElapsedTime();
		fTimes += timeElapsed;
		frames++;
		if (fTimes > 1.0f)
		{
			m_fps = (float)frames / fTimes;
			frames = 0;
			fTimes = 0.0f;
		}

		GuiRender();

		//GetScene()->UpdateWorld(timeElapsed);
		//GetScene()->FlushToPipeline(m_pPipeline.get());
		//GetPipeline()->BeginPipe();
		//GetPipeline()->Render();
		//GetPipeline()->EndPipe();

		
		GRenderDevice->Present();
	}

	void Engine::ResizeFrameBuffer(int nWidth, int nHeight)
	{
		LostDevice();
		ResetDevice();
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