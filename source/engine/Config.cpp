#include "stdHeader.h"
#include "Config.h"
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

	const string& Config::GetResourcePath() const
	{
#if defined(__ANDROID__)
		static string resourcePath = "assets/";
#else
		static string resourcePath = "../res/";
#endif
		return resourcePath;
	}

	const string& Config::GetShaderPath() const
	{
#if defined(__ANDROID__)
		static string shaderPath = "shaders/";
#else
		static string shaderPath = "../dev/data/fx/";
#endif
		return shaderPath;
	}

	const string& Config::GetAssetPath() const
	{
#if defined(__ANDROID__)
		static string assetPath = "assets/";
#else
		static string assetPath = "../dev/data/asset/";
#endif
		return assetPath;
	}

};