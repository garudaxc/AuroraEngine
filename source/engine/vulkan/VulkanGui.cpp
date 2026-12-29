#include "vulkan/VulkanInternal.h"
#include "Core/StartupProfiler.h"
#include "imgui_impl_vulkan.h"
#if defined(_WIN32)
#include "PlatformWin.h"
#include "imgui_impl_win32.h"
#elif defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
#include "GuiTouch.h"
#endif

namespace Aurora
{
namespace VulkanDetail
{

bool RenderDeviceVulkan::EnableGui(CScreen* screen)
{
    try
    {
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16};
        VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        pool.maxSets = size.descriptorCount;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &size;
        Check(vkCreateDescriptorPool(device_, &pool, nullptr, &guiPool_), "create Vulkan GUI descriptor pool");
        IMGUI_CHECKVERSION();
        gui_ = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
#if defined(_WIN32)
        if (!ImGui_ImplWin32_Init(GetHWNDFromScreen(screen)))
            throw std::runtime_error("ImGui Win32 initialization failed");
#elif defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
        if (!ImGuiTouch_Init(screen))
            throw std::runtime_error("ImGui touch initialization failed");
#endif
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan GUI: %s", e.what());
        GuiEnd();
        return false;
    }
}

void RenderDeviceVulkan::RebuildGuiRenderer()
{
    GA_STARTUP_SCOPE("ui.upload_font_atlas", "ui");
    if (guiRendererReady_)
    {
        ImGui_ImplVulkan_Shutdown();
        guiRendererReady_ = false;
        Check(vkResetDescriptorPool(device_, guiPool_, 0), "reset Vulkan GUI descriptor pool");
    }
    ImGui_ImplVulkan_InitInfo info{};
    info.Instance = instance_;
    info.PhysicalDevice = physical_;
    info.Device = device_;
    info.QueueFamily = family_;
    info.Queue = queue_;
    info.DescriptorPool = guiPool_;
    info.MinImageCount = info.ImageCount = 2;
    info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    info.CheckVkResultFn = [](VkResult result) { Check(result, "ImGui Vulkan"); };
    guiRendererReady_ = true;
    if (!ImGui_ImplVulkan_Init(&info, GetRenderPass(ColorFormat, DepthFormat)))
        throw std::runtime_error("ImGui Vulkan initialization failed");
    Upload([](VkCommandBuffer command) {
        if (!ImGui_ImplVulkan_CreateFontsTexture(command))
            throw std::runtime_error("ImGui Vulkan font upload failed");
    });
    ImGui_ImplVulkan_DestroyFontUploadObjects();
}

void RenderDeviceVulkan::GuiStartFrame()
{
    if (!gui_) return;
    auto& io = ImGui::GetIO();
    try
    {
        // The Viewer may replace the atlas before NewFrame when DPI or font settings change.
        if (!guiRendererReady_ || !io.Fonts->IsBuilt())
            RebuildGuiRenderer();
        ImGui_ImplVulkan_NewFrame();
    }
    catch (const std::exception& e)
    {
        failed_ = true;
        GLog->Error("Vulkan GUI font setup: %s", e.what());
        // Complete this UI frame so the caller can exit through the normal Present failure path.
        io.Fonts->Build();
    }
#if defined(_WIN32)
    ImGui_ImplWin32_NewFrame();
    io.DisplaySize = ImVec2(static_cast<float>(extent_.width), static_cast<float>(extent_.height));
    io.DisplayFramebufferScale = ImVec2(1, 1);
#elif defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
    ImGuiTouch_NewFrame(1.0f / 60.0f, static_cast<float>(extent_.width), static_cast<float>(extent_.height));
#endif
    ImGui::NewFrame();
}

void RenderDeviceVulkan::GuiDraw()
{
    if (!gui_) return;
    ImGui::Render();
    ImDrawData* drawData = ImGui::GetDrawData();
    if (drawData && Profiler::Get().IsCapturing())
    {
        std::uint32_t uiDraws = 0;
        for (int n = 0; n < drawData->CmdListsCount; ++n)
            uiDraws += static_cast<std::uint32_t>(drawData->CmdLists[n]->CmdBuffer.Size);
        Profiler::Get().RecordUiDrawStats(uiDraws,
            static_cast<std::uint64_t>(drawData->TotalIdxCount) / 3u,
            static_cast<std::uint64_t>(drawData->TotalVtxCount));
    }
    if (!failed_ && outputStack_.empty() && output_.color == mainColor_.get() && output_.depth == mainDepth_.get())
    {
        try
        {
            BeginOutputPass("UI");
            ImGui_ImplVulkan_RenderDrawData(drawData, frame_);
        }
        catch (const std::exception& e)
        {
            failed_ = true;
            GLog->Error("Vulkan GUI draw: %s", e.what());
        }
    }
}

void RenderDeviceVulkan::GuiEnd()
{
    if (gui_)
    {
        vkDeviceWaitIdle(device_);
        ImGuiContext* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(gui_);
        const auto& io = ImGui::GetIO();
        if (guiRendererReady_) ImGui_ImplVulkan_Shutdown();
        guiRendererReady_ = false;
#if defined(_WIN32)
        if (io.BackendPlatformName) ImGui_ImplWin32_Shutdown();
#elif defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
        if (io.BackendPlatformName) ImGuiTouch_Shutdown();
#endif
        ImGui::DestroyContext(gui_);
        if (previous != gui_)
            ImGui::SetCurrentContext(previous);
        gui_ = nullptr;
    }
    if (guiPool_) vkDestroyDescriptorPool(device_, guiPool_, nullptr);
    guiPool_ = VK_NULL_HANDLE;
}

} // namespace VulkanDetail
} // namespace Aurora
