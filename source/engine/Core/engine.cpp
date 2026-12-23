#include "Core/stdheader.h"
#include "Core/Engine.h"
#include "Render/Renderer.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/StartupProfiler.h"
#include "Core/Timer.h"
#include "Resource/ResourceManager.h"
#include "Scene/Input.h"
#include "Resource/MaterialSystem.h"
#include "Resource/Texture.h"
#include "Core/Config.h"
#include "System/dirent.h"
#include "Scene/Mesh.h"
#include "Render/Gui.h"
#include "System/Platform.h"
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
		if (GEngine == nullptr)
		{
			GEngine = new Engine();
		}
		return GEngine;
	}


	Engine::Engine():m_fps(60.f)
	{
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

	
	bool Engine::Init(CScreen* InScreen, std::optional<RendererType> rendererOverride)
	{
		Config::Initialize();

		GLog->Initialize();
		mPlatformInitialized = true;

		const auto commandLineRenderer = ParseRendererOverride(mCommandLine);
		if (!rendererOverride)
			rendererOverride = commandLineRenderer;
		if (!rendererOverride)
		{
			const auto* app = Application::GetCurrentApplication();
			rendererOverride = app ? app->GetPreferredRendererType() : IRenderDevice::GetDefaultType();
		}

		InitPlatform();

		bool deviceCreated = false;
		{
			GA_STARTUP_SCOPE("rhi.create_device", "rhi");
			deviceCreated = IRenderDevice::CreateDevice(*rendererOverride, InScreen) != nullptr;
		}
		if (!deviceCreated)
		{
			GLog->Error("Engine initialization failed: renderer creation failed.");
			return false;
		}
		GA_STARTUP_MARK("device_ready");

		m_pTimer = std::make_unique<Timer>();

		m_pResourceManager = std::make_unique<ResourceManager>();
		m_pResourceManager->Init();

		GTextureManager.Initialize();

		GMeshManager.Initialize();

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
			MaterialSystem::Shutdown();
			GMeshManager.Finalize();
			GTextureManager.Finalize();
			m_pResourceManager->CleanUp();
			m_pResourceManager.reset();
		}

		if (GRenderDevice)
		{
			GRenderDevice->Shutdown();
			GRenderDevice = nullptr;
		}

		m_pTimer.reset();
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

		{
			GA_PROFILE_SCOPE_CAT("GuiRender", ProfileCategory::UI);
			GuiRender();
		}
		{
			GA_PROFILE_SCOPE_CAT("Present", ProfileCategory::Present);
			return GRenderDevice->Present();
		}
	}

	bool Engine::ResizeFrameBuffer(uint width, uint height)
	{
		return GRenderDevice->ResizeFrameBuffer(width, height);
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
	
	std::optional<RendererType> Engine::ParseRendererOverride(const String& cmd)
	{
		GLog->Info("command line : %s", cmd.c_str());

		Array<String> tokens;
		int numTokens = Util::SplitString(cmd, ' ', tokens);
		std::optional<RendererType> renderer;
		for (int Index = 0; Index < numTokens; ++Index)
		{
			if (tokens[Index] == "-renderer")
			{
				++Index;
				if (Index < numTokens)
				{
					if (tokens[Index] == "opengl")
						renderer = OpenGL;
					else if (tokens[Index] == "vulkan")
						renderer = Vulkan;
					else if (tokens[Index] == "dx11")
						renderer = DirectX11;
					else
						renderer = IRenderDevice::GetDefaultType();
				}
				else
				{
					renderer = IRenderDevice::GetDefaultType();
				}
			}
		}

		return renderer;
	}



}
