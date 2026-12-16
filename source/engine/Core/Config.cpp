#include "Core/stdheader.h"
#include "Core/Config.h"
namespace Aurora
{
	static Config* s_pConfig = nullptr;
	void Config::Initialize()
	{
		assert(s_pConfig == nullptr);
		s_pConfig = new Config();
	}

	void Config::Finalize()
	{
		assert(s_pConfig != nullptr);
		delete s_pConfig;
		s_pConfig = nullptr;
	}

	Config* Config::Get()
	{
		assert(s_pConfig != nullptr);
		return s_pConfig;
	}


	Config::Config()
	{

	}

	Config::~Config()
	{
	}

	const std::string& Config::GetResourcePath() const
	{
#if defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
		static std::string resourcePath = "assets/";
#else
		static std::string resourcePath = "../res/";
#endif
		return resourcePath;
	}

	const std::string& Config::GetShaderPath() const
	{
#if defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
		static std::string shaderPath = "shaders/";
#else
		static std::string shaderPath = "../dev/data/fx/";
#endif
		return shaderPath;
	}

	const std::string& Config::GetAssetPath() const
	{
#if defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
		static std::string assetPath = "assets/";
#else
		static std::string assetPath = "../dev/data/asset/";
#endif
		return assetPath;
	}

};