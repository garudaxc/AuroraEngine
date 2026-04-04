#ifndef GACONFIG_H
#define GACONFIG_H

#include <string>

//#define __declspec(dllexport)
#ifdef _MSC_VER
#pragma warning(disable : 4251)
#endif

namespace Aurora
{
	class Config
	{
	public:
		Config();
		~Config();

		static void			Initialize();
		static void			Finalize();
		static Config*		Get();

		const std::string&	GetResourcePath() const;

		const std::string&	GetShaderPath() const;

		const std::string&	GetAssetPath() const;

	};
};



#endif