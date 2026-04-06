#pragma once

#include "Core/stdheader.h"

namespace Aurora
{

class Material;
class MaterialInstance;

class MaterialSystem
{
public:
    static void Initialize();
    static void Shutdown();

    static shared_ptr<Material> Create(const String& shaderAssetPath);
    static shared_ptr<MaterialInstance> CreateInstance(const String& shaderAssetPath);
};

}  // namespace Aurora
