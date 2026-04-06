#include "Resource/MaterialSystem.h"

#include "Core/Log.h"
#include "Resource/Material.h"
#include "Resource/MaterialInstance.h"
#include "Shader/ShaderEffect.h"
#include "Shader/ShaderSystem/AuroraShaderLoader.h"

namespace Aurora
{

namespace
{

map<String, weak_ptr<Material>> g_materialCache;
map<String, weak_ptr<ShaderEffect>> g_effectCache;

String ResolveShaderAssetPath(const String& shaderAssetPath)
{
    const String prefix = "resource:shader/";
    if (shaderAssetPath.rfind(prefix, 0) == 0)
    {
        return String("..\\dev\\data\\shader\\") + shaderAssetPath.substr(prefix.size());
    }
    return shaderAssetPath;
}

ShaderEffectPtr LoadOrCreateEffect(const String& shaderAssetPath)
{
    const String resolvedPath = ResolveShaderAssetPath(shaderAssetPath);

    auto it = g_effectCache.find(resolvedPath);
    if (it != g_effectCache.end())
    {
        ShaderEffectPtr cached = it->second.lock();
        if (cached != nullptr)
        {
            return cached;
        }
    }

    const ShaderEffectPtr created = CreateShaderEffectFromAsset(resolvedPath, GActiveRendererType);
    if (created != nullptr)
    {
        g_effectCache[resolvedPath] = created;
    }
    return created;
}

void ApplyAuroraDefaults(const String& shaderAssetPath, Material& material)
{
    const String resolvedPath = ResolveShaderAssetPath(shaderAssetPath);
    AuroraLoadedShaderStages loaded;
    const AuroraShaderError err = AuroraLoadShaderAssetFromFile(resolvedPath, GActiveRendererType, loaded);
    if (!err.ok)
    {
        if (GLog != nullptr)
        {
            GLog->Warning("MaterialSystem: skipped property defaults for \"%s\": %s",
                          resolvedPath.c_str(),
                          err.message.c_str());
        }
        return;
    }

    for (const AuroraShaderProperty& prop : loaded.document.properties)
    {
        switch (prop.type)
        {
        case AuroraPropertyType::Float:
            material.SetFloat(prop.name, prop.defaultValue[0]);
            break;
        case AuroraPropertyType::Float2:
            material.SetFloat2(prop.name, Vector2f(prop.defaultValue[0], prop.defaultValue[1]));
            break;
        case AuroraPropertyType::Float3:
            material.SetFloat3(prop.name, Vector3f(prop.defaultValue[0], prop.defaultValue[1], prop.defaultValue[2]));
            break;
        case AuroraPropertyType::Float4:
            material.SetFloat4(prop.name,
                               Vector4f(prop.defaultValue[0], prop.defaultValue[1], prop.defaultValue[2], prop.defaultValue[3]));
            break;
        case AuroraPropertyType::Matrix4x4:
            material.SetMatrix(prop.name, Matrix4f(prop.defaultValue));
            break;
        }
    }
}

}  // namespace

void MaterialSystem::Initialize()
{
    g_materialCache.clear();
    g_effectCache.clear();
}

void MaterialSystem::Shutdown()
{
    g_materialCache.clear();
    g_effectCache.clear();
}

shared_ptr<Material> MaterialSystem::Create(const String& shaderAssetPath)
{
    const String resolvedPath = ResolveShaderAssetPath(shaderAssetPath);
    auto it = g_materialCache.find(resolvedPath);
    if (it != g_materialCache.end())
    {
        auto cached = it->second.lock();
        if (cached != nullptr)
        {
            return cached;
        }
    }

    ShaderEffectPtr effect = LoadOrCreateEffect(shaderAssetPath);
    if (effect == nullptr)
    {
        if (GLog != nullptr)
        {
            GLog->Error("MaterialSystem::Create failed: effect is null for \"%s\"", resolvedPath.c_str());
        }
        return nullptr;
    }

    auto material = make_shared<Material>(effect);
    ApplyAuroraDefaults(resolvedPath, *material);
    g_materialCache[resolvedPath] = material;
    return material;
}

shared_ptr<MaterialInstance> MaterialSystem::CreateInstance(const String& shaderAssetPath)
{
    shared_ptr<Material> material = Create(shaderAssetPath);
    if (material == nullptr)
    {
        return nullptr;
    }
    return material->CreateInstance();
}

}  // namespace Aurora
