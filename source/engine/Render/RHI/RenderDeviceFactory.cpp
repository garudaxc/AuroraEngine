#include "Render/RHI/Renderer.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/RHI/FrameReadback.h"
#include "Shader/ShaderAsset.h"
#include "Core/Log.h"
#if defined(_WIN32) && defined(USE_DX11)
#include "DX11/FrameReadbackDX11.h"
#include "DX11/ShaderAssetsDX11.h"
#endif
#if defined(USE_VULKAN)
#include "vulkan/VulkanRenderer.h"
#include "vulkan/VulkanShaderAssets.h"
#endif

namespace Aurora
{

RendererType IRenderDevice::GetDefaultType()
{
#if defined(USE_VULKAN)
    return RendererType::Vulkan;
#elif defined(_WIN32) && defined(USE_DX11)
    return RendererType::DirectX11;
#else
    return RendererType::OpenGL;
#endif
}

std::optional<RendererType> IRenderDevice::GetActiveType()
{
    if (GRenderDevice)
        return GActiveRendererType;
    return {};
}

bool ReadRenderFrame(FramePixels& frame)
{
#if defined(_WIN32) && defined(USE_DX11)
    if (IRenderDevice::GetActiveType() == RendererType::DirectX11)
        return ReadDx11Frame(frame);
#endif
#if defined(USE_VULKAN)
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
        return ReadVulkanFrame(frame);
#endif
    return false;
}

std::unique_ptr<IShaderAssetLibrary> OpenShaderAssets(const std::filesystem::path& root,
    const std::filesystem::path& pack, std::string& error)
{
#if defined(_WIN32) && defined(USE_DX11)
    if (IRenderDevice::GetActiveType() == RendererType::DirectX11)
    {
        auto assets = std::make_unique<ShaderAssetsDX11>();
        if (pack.empty() ? assets->OpenSources(root, error) : assets->OpenPack(pack, error))
            return assets;
        return {};
    }
#endif
#if defined(USE_VULKAN)
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
    {
        auto assets = std::make_unique<VulkanShaderAssets>();
        if (pack.empty() ? assets->OpenDirectory(root, error) : assets->OpenPack(pack, error))
            return assets;
        return {};
    }
#endif
    error = "The active renderer does not support this shader asset source.";
    return {};
}

namespace
{
const char* RendererName(RendererType type)
{
    switch (type)
    {
    case RendererType::DirectX11: return "DirectX 11";
    case RendererType::OpenGL: return "OpenGL";
    case RendererType::Vulkan: return "Vulkan";
    }
    return "Unknown";
}
}

#if defined(_WIN32)

bool CreateOpenGLDevice(CScreen* InScreen);

#if defined(USE_DX11)
bool CreateDX11Device(CScreen* InScreen);
#endif
#if defined(USE_VULKAN)
IRenderDevice* CreateVulkanDevice(CScreen* screen);
#endif

IRenderDevice* IRenderDevice::CreateDevice(RendererType InType, CScreen* InScreen)
{
    if (IsMobileRender() && InType != RendererType::Vulkan)
    {
        GLog->Error("CreateDevice: the mobile render profile requires Vulkan.");
        return nullptr;
    }
    LockRenderProfile();
    IRenderDevice* device = nullptr;
    if (InType == RendererType::DirectX11)
    {
#if defined(USE_DX11)
        device = CreateDX11Device(InScreen) ? GRenderDevice : nullptr;
#else
        GLog->Error("CreateDevice: DirectX11 requested but engine was built without USE_DX11.");
#endif
    }
    else if (InType == RendererType::OpenGL)
    {
        device = CreateOpenGLDevice(InScreen) ? GRenderDevice : nullptr;
    }
    else if (InType == RendererType::Vulkan)
    {
#if defined(USE_VULKAN)
        device = CreateVulkanDevice(InScreen);
#else
        GLog->Error("CreateDevice: Vulkan requested but engine was built without USE_VULKAN.");
#endif
    }

    if (device)
        GLog->Info("Active RHI: %s", RendererName(GActiveRendererType));
    return device;
}

#elif defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)

#if defined(USE_VULKAN)
IRenderDevice* CreateVulkanDevice(CScreen* screen);
#endif

IRenderDevice* IRenderDevice::CreateDevice(RendererType InType, CScreen* InScreen)
{
    IRenderDevice* device = nullptr;
    if (InType == RendererType::Vulkan)
    {
#if defined(USE_VULKAN)
        device = CreateVulkanDevice(InScreen);
#else
        GLog->Error("CreateDevice: Vulkan requested without USE_VULKAN.");
#endif
    }
    else
    {
        GLog->Error("CreateDevice: This build only supports RendererType::Vulkan.");
    }

    if (device)
        GLog->Info("Active RHI: %s", RendererName(GActiveRendererType));
    return device;
}

#else

IRenderDevice* IRenderDevice::CreateDevice(RendererType InType, CScreen* InScreen)
{
    (void)InType;
    (void)InScreen;
    GLog->Error("CreateDevice: unsupported platform.");
    return GRenderDevice;
}

#endif

}  // namespace Aurora
