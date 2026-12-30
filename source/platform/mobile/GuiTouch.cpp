#include "GuiTouch.h"
#include "Render/RHI/Gui.h"
#include "Render/RHI/Renderer.h"
#include "imgui.h"

#if defined(USE_VULKAN)
#include "vulkan/VulkanRenderer.h"
#endif

#include <cfloat>

namespace Aurora
{

namespace
{

struct ImGuiTouchState
{
    bool initialized = false;
    bool active = false;
    bool downSinceLastFrame = false;
    bool pendingRelease = false;
    bool holdPosForRelease = false;
    int32 pointerId = -1;
    ImVec2 pos{-FLT_MAX, -FLT_MAX};
};

ImGuiTouchState g_touch;

}  // namespace

bool ImGuiTouch_Init(CScreen*)
{
    ImGuiIO& io = ImGui::GetIO();
    io.BackendPlatformName = "imgui_impl_touch";
    io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
    io.MouseDown[0] = false;
    g_touch = ImGuiTouchState{};
    g_touch.initialized = true;
    return true;
}

void ImGuiTouch_HandleTouch(const TouchEvent& event)
{
    if (!g_touch.initialized)
    {
        return;
    }

    switch (event.Type)
    {
    case TouchEvent::TouchDown:
        if (!g_touch.active)
        {
            g_touch.pointerId = event.PointerId;
            g_touch.pos = ImVec2(event.xPos, event.yPos);
            g_touch.active = true;
            g_touch.downSinceLastFrame = true;
            g_touch.pendingRelease = false;
            g_touch.holdPosForRelease = false;
        }
        break;

    case TouchEvent::TouchMove:
        if (g_touch.active && event.PointerId == g_touch.pointerId)
        {
            g_touch.pos = ImVec2(event.xPos, event.yPos);
        }
        break;

    case TouchEvent::TouchUp:
        if (g_touch.active && event.PointerId == g_touch.pointerId)
        {
            g_touch.pos = ImVec2(event.xPos, event.yPos);
            if (g_touch.downSinceLastFrame)
            {
                g_touch.pendingRelease = true;
            }
            else
            {
                g_touch.active = false;
                g_touch.pointerId = -1;
                g_touch.holdPosForRelease = true;
            }
        }
        break;

    case TouchEvent::TouchCancel:
        if (g_touch.active && event.PointerId == g_touch.pointerId)
        {
            g_touch.active = false;
            g_touch.downSinceLastFrame = false;
            g_touch.pendingRelease = false;
            g_touch.holdPosForRelease = false;
            g_touch.pointerId = -1;
            g_touch.pos = ImVec2(-FLT_MAX, -FLT_MAX);
        }
        break;
    }
}

void ImGuiTouch_NewFrame(float dt, float width, float height)
{
    ImGuiIO& io = ImGui::GetIO();
    io.DeltaTime = dt > 0.0f ? dt : (1.0f / 60.0f);
    io.DisplaySize = ImVec2(width, height);
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);

    if (g_touch.active)
    {
        io.MousePos = g_touch.pos;
        io.MouseDown[0] = true;
    }
    else if (g_touch.holdPosForRelease)
    {
        // Keep the release position valid for one frame so ImGui click-release widgets fire.
        io.MousePos = g_touch.pos;
        io.MouseDown[0] = false;
        g_touch.holdPosForRelease = false;
    }
    else
    {
        io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
        io.MouseDown[0] = false;
    }

    g_touch.downSinceLastFrame = false;
    if (g_touch.pendingRelease)
    {
        g_touch.pendingRelease = false;
        g_touch.active = false;
        g_touch.pointerId = -1;
        g_touch.holdPosForRelease = true;
    }
}

void ImGuiTouch_Reset()
{
    const bool initialized = g_touch.initialized;
    g_touch = ImGuiTouchState{};
    g_touch.initialized = initialized;
}

void ImGuiTouch_Shutdown()
{
    g_touch = ImGuiTouchState{};
}

void GuiInit(CScreen*)
{
}

bool EnableGui(CScreen* screen)
{
#if defined(USE_VULKAN)
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
    {
        return EnableVulkanGui(screen);
    }
#else
    (void)screen;
#endif
    return false;
}

void InvalidateGuiDeviceObjects()
{
}

void GuiNewFrame()
{
#if defined(USE_VULKAN)
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
    {
        VulkanGuiNewFrame();
    }
#endif
}

void GuiRender()
{
#if defined(USE_VULKAN)
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
    {
        VulkanGuiRender();
    }
#endif
}

void GuiCleanup()
{
#if defined(USE_VULKAN)
    if (IRenderDevice::GetActiveType() == RendererType::Vulkan)
    {
        VulkanGuiCleanup();
    }
#endif
}

}  // namespace Aurora
