#include "Render/RHI/Gui.h"
#include "Render/RHI/Renderer.h"
#if defined(USE_DX11)
#include "DX11/GuiDX11.h"
#endif
#if defined(USE_VULKAN)
#include "vulkan/VulkanRenderer.h"
#endif

namespace Aurora
{

void GuiInit(CScreen*)
{
}

bool EnableGui(CScreen* screen)
{
    const auto renderer = IRenderDevice::GetActiveType();
#if defined(USE_DX11)
    if (renderer == RendererType::DirectX11)
        return EnableDx11Gui(screen);
#endif
#if defined(USE_VULKAN)
    if (renderer == RendererType::Vulkan)
        return EnableVulkanGui(screen);
#endif
    return false;
}

void InvalidateGuiDeviceObjects()
{
#if defined(USE_DX11)
    if (IRenderDevice::GetActiveType() == RendererType::DirectX11)
        InvalidateDx11GuiDeviceObjects();
#endif
    // Vulkan rebuilds its font objects in NewFrame when the atlas changes.
}

void GuiNewFrame()
{
#if defined(USE_DX11)
    if (IRenderDevice::GetActiveType() == RendererType::DirectX11)
        return Dx11GuiNewFrame();
#endif
#if defined(USE_VULKAN)
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
        VulkanGuiNewFrame();
#endif
}

void GuiRender()
{
#if defined(USE_DX11)
    if (IRenderDevice::GetActiveType() == RendererType::DirectX11)
        return Dx11GuiRender();
#endif
#if defined(USE_VULKAN)
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
        VulkanGuiRender();
#endif
}

void GuiCleanup()
{
#if defined(USE_DX11)
    if (IRenderDevice::GetActiveType() == RendererType::DirectX11)
        return Dx11GuiCleanup();
#endif
#if defined(USE_VULKAN)
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
        VulkanGuiCleanup();
#endif
}

}  // namespace Aurora

