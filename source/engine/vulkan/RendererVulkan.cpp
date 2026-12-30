#include "vulkan/VulkanInternal.h"
#include "Render/RHI/RhiDebug.h"
#include "Core/EngineCVars.h"
#include "Render/RHI/RenderProfile.h"
#if defined(_WIN32)
#include "PlatformWin.h"
#elif defined(__ANDROID__)
#include "AndroidHost.h"
#elif defined(GA_PLATFORM_OHOS)
#include "HarmonyHost.h"
#endif

namespace Aurora
{
namespace VulkanDetail
{
namespace
{

void WaitForDeviceIdle(VkDevice device, const char* reason)
{
    const auto start = FrameCapture::Active() ? FrameCapture::NowNs() : 0;
    const auto status = vkDeviceWaitIdle(device);
    if (start) FrameCapture::Cpu("Vk.DeviceWaitIdle", start);
    Check(status, reason);
}

VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDebugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*)
{
    if (!data || !data->pMessage || !GLog)
        return VK_FALSE;
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        GLog->Error("Vulkan validation: %s", data->pMessage);
    else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        GLog->Warning("Vulkan validation: %s", data->pMessage);
    return VK_FALSE;
}

} // namespace

void RenderDeviceVulkan::Initialize(CScreen& screen)
{
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "GaEngine";
    app.apiVersion = VK_API_VERSION_1_1;
#if GA_VULKAN_RAY_TRACING
    uint32 loaderVersion = VK_API_VERSION_1_1;
    auto enumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        vkGetInstanceProcAddr(nullptr, "vkEnumerateInstanceVersion"));
    if (!IsMobileRender() && enumerateInstanceVersion && enumerateInstanceVersion(&loaderVersion) == VK_SUCCESS &&
        loaderVersion >= VK_API_VERSION_1_2)
    {
        app.apiVersion = VK_API_VERSION_1_2;
        instanceApiVersion_ = VK_API_VERSION_1_2;
    }
    else
    {
        instanceApiVersion_ = VK_API_VERSION_1_1;
    }
#endif
#if defined(_WIN32)
    std::vector<const char*> instanceExtensions{VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
#elif defined(__ANDROID__)
    std::vector<const char*> instanceExtensions{VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
#elif defined(GA_PLATFORM_OHOS)
    std::vector<const char*> instanceExtensions{VK_KHR_SURFACE_EXTENSION_NAME, VK_OHOS_SURFACE_EXTENSION_NAME};
#endif
    std::vector<const char*> instanceLayers;
    if (VulkanValidationLayerEnabled())
    {
        uint32 layerCount = 0;
        if (vkEnumerateInstanceLayerProperties(&layerCount, nullptr) == VK_SUCCESS)
        {
            std::vector<VkLayerProperties> layers(layerCount);
            if (vkEnumerateInstanceLayerProperties(&layerCount, layers.data()) == VK_SUCCESS)
            {
                const bool hasValidation = std::any_of(layers.begin(), layers.end(), [](const auto& l) {
                    return std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0;
                });
                if (hasValidation)
                {
                    instanceLayers.push_back("VK_LAYER_KHRONOS_validation");
                }
                else if (GLog)
                {
                    GLog->Warning("Vulkan validation layer VK_LAYER_KHRONOS_validation is unavailable. Continuing without it.");
                }
            }
        }
    }
    // The capture layer can expose debug-utils without the validation layer.
    bool debugUtils = false;
    uint32 extCount = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr) == VK_SUCCESS)
    {
        std::vector<VkExtensionProperties> exts(extCount);
        if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, exts.data()) == VK_SUCCESS)
            debugUtils = std::any_of(exts.begin(), exts.end(), [](const auto& e) {
                return std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
            });
    }
    if (debugUtils) instanceExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    VkInstanceCreateInfo instance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance.pApplicationInfo = &app;
    instance.enabledLayerCount = static_cast<uint32>(instanceLayers.size());
    instance.ppEnabledLayerNames = instanceLayers.empty() ? nullptr : instanceLayers.data();
    instance.enabledExtensionCount = static_cast<uint32>(instanceExtensions.size());
    instance.ppEnabledExtensionNames = instanceExtensions.data();
    Check(vkCreateInstance(&instance, nullptr, &instance_), "vkCreateInstance");
    lifetime_ = std::make_shared<VulkanDeviceLifetime>();
    lifetime_->instance = instance_;
    if (debugUtils)
    {
        beginLabel_ = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
            vkGetInstanceProcAddr(instance_, "vkCmdBeginDebugUtilsLabelEXT"));
        endLabel_ = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
            vkGetInstanceProcAddr(instance_, "vkCmdEndDebugUtilsLabelEXT"));
        if (!beginLabel_ || !endLabel_) { beginLabel_ = nullptr; endLabel_ = nullptr; }
        setName_ = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
            vkGetInstanceProcAddr(instance_, "vkSetDebugUtilsObjectNameEXT"));
    }
    if (debugUtils && !instanceLayers.empty())
    {
        auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT"));
        if (createMessenger)
        {
            VkDebugUtilsMessengerCreateInfoEXT messengerInfo{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            messengerInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            messengerInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            messengerInfo.pfnUserCallback = VulkanDebugCallback;
            if (createMessenger(instance_, &messengerInfo, nullptr, &debugMessenger_) != VK_SUCCESS && GLog)
                GLog->Warning("Failed to create Vulkan debug utils messenger.");
            lifetime_->messenger = debugMessenger_;
        }
    }
#if defined(_WIN32)
    VkWin32SurfaceCreateInfoKHR surface{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    surface.hinstance = GetModuleHandleW(nullptr);
    surface.hwnd = GetHWNDFromScreen(&screen);
    Check(vkCreateWin32SurfaceKHR(instance_, &surface, nullptr, &surface_), "vkCreateWin32SurfaceKHR");
#elif defined(__ANDROID__)
    auto* androidScreen = static_cast<CScreenAndroid*>(&screen);
    ANativeWindow* nativeWindow = androidScreen ? androidScreen->GetNativeWindow() : nullptr;
    if (!nativeWindow)
        throw std::runtime_error("Android ANativeWindow is null");
    VkAndroidSurfaceCreateInfoKHR surface{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    surface.window = nativeWindow;
    Check(vkCreateAndroidSurfaceKHR(instance_, &surface, nullptr, &surface_), "vkCreateAndroidSurfaceKHR");
#elif defined(GA_PLATFORM_OHOS)
    VkSurfaceCreateInfoOHOS surface{VK_STRUCTURE_TYPE_SURFACE_CREATE_INFO_OHOS};
    surface.window = static_cast<HarmonyScreen&>(screen).NativeWindowHandle();
    if (!surface.window)
        throw std::runtime_error("HarmonyOS native window is null");
    const auto createSurface = reinterpret_cast<PFN_vkCreateSurfaceOHOS>(
        vkGetInstanceProcAddr(instance_, "vkCreateSurfaceOHOS"));
    if (!createSurface)
        throw std::runtime_error("Vulkan VK_OHOS_surface is unavailable");
    Check(createSurface(instance_, &surface, nullptr, &surface_), "vkCreateSurfaceOHOS");
#endif
    SelectDevice();

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = family_;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    std::vector<const char*> enabledExtensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceFeatures available{};
    vkGetPhysicalDeviceFeatures(physical_, &available);
    VkPhysicalDeviceProperties deviceProps{};
    vkGetPhysicalDeviceProperties(physical_, &deviceProps);
    extendedStorage_ = available.shaderStorageImageExtendedFormats != VK_FALSE;
    supportsDrawIndirectFirstInstance_ = available.drawIndirectFirstInstance != VK_FALSE;
    supportsMultiDrawIndirect_ = available.multiDrawIndirect != VK_FALSE;
    supportsAnisotropy_ = available.samplerAnisotropy != VK_FALSE;
    maxSamplerAnisotropy_ = supportsAnisotropy_
        ? (std::min)(deviceProps.limits.maxSamplerAnisotropy, 16.0f)
        : 1.0f;
    supportsAstcLdr_ = available.textureCompressionASTC_LDR != VK_FALSE;
    // Android's mobile texture path uses uncompressed fallbacks on non-BC devices.
    // Keep the PC preview on that path without claiming support for ASTC.
    supportsBc_ = available.textureCompressionBC != VK_FALSE;
#if defined(_WIN32)
    if (IsMobileRender()) supportsBc_ = false;
#endif
    VkPhysicalDeviceFeatures enabledFeatures{};
    enabledFeatures.shaderStorageImageExtendedFormats = available.shaderStorageImageExtendedFormats;
    enabledFeatures.drawIndirectFirstInstance = supportsDrawIndirectFirstInstance_ ? VK_TRUE : VK_FALSE;
    enabledFeatures.multiDrawIndirect = supportsMultiDrawIndirect_ ? VK_TRUE : VK_FALSE;
    enabledFeatures.fillModeNonSolid = supportsFillModeNonSolid_ ? VK_TRUE : VK_FALSE;
    enabledFeatures.samplerAnisotropy = supportsAnisotropy_ ? VK_TRUE : VK_FALSE;
    enabledFeatures.textureCompressionASTC_LDR = supportsAstcLdr_ ? VK_TRUE : VK_FALSE;
    enabledFeatures.textureCompressionBC = supportsBc_ ? VK_TRUE : VK_FALSE;

    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device.queueCreateInfoCount = 1;
    device.pQueueCreateInfos = &queue;
    device.pEnabledFeatures = &enabledFeatures;
#if GA_VULKAN_RAY_TRACING
    VkPhysicalDeviceVulkan12Features vk12Features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    if (supportsRayTracing_)
    {
        enabledExtensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        enabledExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        enabledExtensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        vk12Features.bufferDeviceAddress = VK_TRUE;
        asFeatures.accelerationStructure = VK_TRUE;
        rayQueryFeatures.rayQuery = VK_TRUE;
        vk12Features.pNext = &asFeatures;
        asFeatures.pNext = &rayQueryFeatures;
        device.pNext = &vk12Features;
    }
#endif
    device.enabledExtensionCount = static_cast<uint32>(enabledExtensions.size());
    device.ppEnabledExtensionNames = enabledExtensions.data();
    Check(vkCreateDevice(physical_, &device, nullptr, &device_), "vkCreateDevice");
    lifetime_->device = device_;
#if GA_VULKAN_RAY_TRACING
    if (supportsRayTracing_)
    {
        LoadRayTracingFunctions();
        if (GLog)
            GLog->Info("Vulkan ray tracing (VK_KHR_acceleration_structure + VK_KHR_ray_query): enabled");
    }
    else if (GLog)
    {
        GLog->Info("Vulkan ray tracing: disabled");
    }
#endif
    vkGetDeviceQueue(device_, family_, 0, &queue_);
    vkGetPhysicalDeviceMemoryProperties(physical_, &memory_);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = family_;
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    Check(vkCreateCommandPool(device_, &pool, nullptr, &commands_), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command.commandPool = commands_;
    command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command.commandBufferCount = 1;
    Check(vkAllocateCommandBuffers(device_, &command, &frame_), "vkAllocateCommandBuffers");
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    Check(vkCreateFence(device_, &fence, nullptr, &fence_), "vkCreateFence");
    const auto size = screen.GetSize();
    CreateTargets(size.Width, size.Height);

    Texture::Desc texture{};
    texture.nWidth = texture.nHeight = texture.nDepth = texture.nMipLevels = 1;
    texture.nFormat = Surface::FMT_R8G8B8A8;
    constexpr uint32 white = 0xffffffff;
    fallbackTexture_ = CreateTexture2D(texture, {&white, sizeof(white), sizeof(white)});
    if (!fallbackTexture_)
        throw std::runtime_error("cannot create Vulkan fallback texture");
    const std::array<Texture::InitialData, 6> whiteFaces{{
        {&white, sizeof(white), sizeof(white)}, {&white, sizeof(white), sizeof(white)},
        {&white, sizeof(white), sizeof(white)}, {&white, sizeof(white), sizeof(white)},
        {&white, sizeof(white), sizeof(white)}, {&white, sizeof(white), sizeof(white)},
    }};
    fallbackCubeTexture_ = CreateTextureCube(texture, whiteFaces.data(), whiteFaces.size());
    if (!fallbackCubeTexture_)
        throw std::runtime_error("cannot create Vulkan fallback cube texture");
    Texture::Desc arrayDesc = texture;
    arrayDesc.nDepth = 1;
    const Texture::InitialData whiteSlice{&white, sizeof(white), sizeof(white)};
    fallbackTextureArray_ = CreateTexture2DArray(arrayDesc, &whiteSlice, 1);
    if (!fallbackTextureArray_)
        throw std::runtime_error("cannot create Vulkan fallback 2D array texture");
    static uint64 nextGeneration = 0;
    generation_ = ++nextGeneration;
}

void RenderDeviceVulkan::SelectDevice()
{
    uint32 count = 0;
    Check(vkEnumeratePhysicalDevices(instance_, &count, nullptr), "vkEnumeratePhysicalDevices");
    std::vector<VkPhysicalDevice> devices(count);
    Check(vkEnumeratePhysicalDevices(instance_, &count, devices.data()), "vkEnumeratePhysicalDevices");
    for (const auto physical : devices)
    {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_1)
            continue;
        uint32 extensionCount = 0;
        Check(vkEnumerateDeviceExtensionProperties(physical, nullptr, &extensionCount, nullptr), "query Vulkan extensions");
        std::vector<VkExtensionProperties> extensions(extensionCount);
        Check(vkEnumerateDeviceExtensionProperties(physical, nullptr, &extensionCount, extensions.data()),
            "query Vulkan extensions");
        if (std::none_of(extensions.begin(), extensions.end(), [](const auto& item) {
            return std::strcmp(item.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
        }))
            continue;

        uint32 queues = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &queues, nullptr);
        std::vector<VkQueueFamilyProperties> families(queues);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &queues, families.data());
        auto selected = queues;
        for (uint32 i = 0; i < queues; ++i)
        {
            VkBool32 present = VK_FALSE;
            Check(vkGetPhysicalDeviceSurfaceSupportKHR(physical, i, surface_, &present), "query Vulkan present support");
            if (!present || !(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                continue;
            if (selected == queues || (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
                selected = i;
            if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
                break;
        }
        if (selected == queues)
            continue;
        VkPhysicalDeviceFeatures features{};
        vkGetPhysicalDeviceFeatures(physical, &features);
        physical_ = physical;
        family_ = selected;
        timestampBits_ = families[selected].timestampValidBits;
        timestampPeriod_ = properties.limits.timestampPeriod;
        supportsCompute_ = (families[selected].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
        supportsFillModeNonSolid_ = features.fillModeNonSolid != VK_FALSE;
        uniformAlignment_ = (std::max)(VkDeviceSize{1}, properties.limits.minUniformBufferOffsetAlignment);
        maxUniformRange_ = properties.limits.maxUniformBufferRange;
        maxStorageRange_ = properties.limits.maxStorageBufferRange;
        maxTargetExtent_ = {(std::min)(properties.limits.maxFramebufferWidth, properties.limits.maxImageDimension2D),
            (std::min)(properties.limits.maxFramebufferHeight, properties.limits.maxImageDimension2D)};
        std::copy_n(properties.limits.maxComputeWorkGroupCount, maxComputeGroups_.size(), maxComputeGroups_.begin());
#if GA_VULKAN_RAY_TRACING
        deviceApiVersion_ = properties.apiVersion;
        QueryRayTracingSupport(physical, extensions);
#endif
        GLog->Info("Vulkan device: %s (API %u.%u.%u)", properties.deviceName,
            VK_VERSION_MAJOR(properties.apiVersion), VK_VERSION_MINOR(properties.apiVersion),
            VK_VERSION_PATCH(properties.apiVersion));
        return;
    }
    throw std::runtime_error("no Vulkan 1.1 device with a graphics/present queue and VK_KHR_swapchain");
}

void RenderDeviceVulkan::PrepareForShutdown() noexcept
{
    if (device_ && vkDeviceWaitIdle(device_) == VK_SUCCESS && frame_)
    {
        // A failed draw or capture can leave an unsubmitted frame referencing Viewer resources.
        vkResetCommandBuffer(frame_, 0);
        activeFramebuffer_ = nullptr;
        recording_ = false;
        outputStack_.clear();
        framebuffers_.clear();
        sampledTargets_.clear();
        streamingUploads_.clear();
    }
}

RenderDeviceVulkan::~RenderDeviceVulkan()
{
    if (GRenderDevice == this)
        GRenderDevice = nullptr;
    if (device_)
    {
        PrepareForShutdown();
        GuiEnd();
        DestroySwapchain();
        framebuffers_.clear();
        sampledTargets_.clear();
        streamingUploads_.clear();
        pipelines_.clear();
        computePipelines_.clear();
        computeUniforms_.clear();
        if (computePool_) vkDestroyDescriptorPool(device_, computePool_, nullptr);
        for (const auto pool : drawPools_) vkDestroyDescriptorPool(device_, pool, nullptr);
        for (const auto& sampler : samplers_) vkDestroySampler(device_, sampler.second, nullptr);
        fallbackTexture_.reset();
        fallbackCubeTexture_.reset();
        fallbackTextureArray_.reset();
        uniformPages_.clear();
        mainFramebuffer_.reset();
        mainColor_.reset();
        mainDepth_.reset();
        for (const auto& entry : renderPasses_) vkDestroyRenderPass(device_, entry.second, nullptr);
        renderPasses_.clear();
        if (capturePool_) vkDestroyQueryPool(device_, capturePool_, nullptr);
        if (intervalPool_) vkDestroyQueryPool(device_,intervalPool_,nullptr);
        if (frameStamps_) vkDestroyQueryPool(device_, frameStamps_, nullptr);
        if (fence_) vkDestroyFence(device_, fence_, nullptr);
        if (commands_) vkDestroyCommandPool(device_, commands_, nullptr);
    }
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    lifetime_.reset();
}

uint32 RenderDeviceVulkan::MemoryType(uint32 bits, VkMemoryPropertyFlags flags) const
{
    for (uint32 i = 0; i < memory_.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory_.memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    throw std::runtime_error("no compatible Vulkan memory type");
}

std::unique_ptr<BufferStorage> RenderDeviceVulkan::AllocateBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
    VkMemoryPropertyFlags properties)
{
    auto result = std::make_unique<BufferStorage>(lifetime_);
    result->size = size;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    Check(vkCreateBuffer(device_, &info, nullptr, &result->buffer), "vkCreateBuffer");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, result->buffer, &requirements);
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = MemoryType(requirements.memoryTypeBits, properties);
#if GA_VULKAN_RAY_TRACING
    VkMemoryAllocateFlagsInfo allocFlags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
    {
        allocFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        allocation.pNext = &allocFlags;
    }
#endif
    Check(vkAllocateMemory(device_, &allocation, nullptr, &result->memory), "allocate Vulkan buffer memory");
    Check(vkBindBufferMemory(device_, result->buffer, result->memory, 0), "vkBindBufferMemory");
    if (properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
        Check(vkMapMemory(device_, result->memory, 0, VK_WHOLE_SIZE, 0, &result->mapped), "vkMapMemory");
    return result;
}

std::unique_ptr<ImageStorage> RenderDeviceVulkan::AllocateImage(VkExtent2D size, VkFormat format,
    VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32 mipLevels, uint32 arrayLayers,
    VkImageCreateFlags createFlags, VkImageViewType viewType)
{
    auto result = std::make_unique<ImageStorage>(lifetime_);
    result->format = format;
    result->extent = size;
    result->aspect = aspect;
    result->usage = usage;
    result->mipLevels = mipLevels;
    result->arrayLayers = arrayLayers;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.flags = createFlags;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {size.width, size.height, 1};
    info.mipLevels = mipLevels;
    info.arrayLayers = arrayLayers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = usage;
    Check(vkCreateImage(device_, &info, nullptr, &result->image), "vkCreateImage");
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, result->image, &requirements);
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    Check(vkAllocateMemory(device_, &allocation, nullptr, &result->memory), "allocate Vulkan image memory");
    Check(vkBindImageMemory(device_, result->image, result->memory, 0), "vkBindImageMemory");
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = result->image;
    view.viewType = viewType;
    view.format = format;
    view.subresourceRange = {aspect, 0, mipLevels, 0, arrayLayers};
    Check(vkCreateImageView(device_, &view, nullptr, &result->view), "vkCreateImageView");
    result->mipLayouts.assign(mipLevels, VK_IMAGE_LAYOUT_UNDEFINED);
    if (usage & VK_IMAGE_USAGE_STORAGE_BIT)
    {
        result->mipViews.resize(mipLevels, VK_NULL_HANDLE);
        for (uint32 mip = 0; mip < mipLevels; ++mip)
        {
            VkImageViewCreateInfo mipView = view;
            mipView.viewType = VK_IMAGE_VIEW_TYPE_2D;
            mipView.subresourceRange = {aspect, mip, 1, 0, 1};
            Check(vkCreateImageView(device_, &mipView, nullptr, &result->mipViews[mip]), "vkCreateImageView (mip)");
        }
    }
    return result;
}

RenderDeviceCaps RenderDeviceVulkan::GetCapabilities() const
{
    RenderDeviceCaps caps{};
    if (!device_)
        return caps;
    caps.compute = supportsCompute_;
#if GA_VULKAN_RAY_TRACING
    caps.rayTracing = supportsRayTracing_;
#else
    caps.rayTracing = false;
#endif
    caps.drawIndirect = true;
    caps.drawIndirectFirstInstance = supportsDrawIndirectFirstInstance_;
    caps.multiDrawIndirect = supportsMultiDrawIndirect_;
    caps.textureCompressionBC = supportsBc_;
    caps.textureCompressionASTC = supportsAstcLdr_;
    caps.fillModeNonSolid = supportsFillModeNonSolid_;
    caps.samplerAnisotropy = supportsAnisotropy_;
    caps.maxSamplerAnisotropy = maxSamplerAnisotropy_;
    caps.maxTexture2DSize = (std::min)(maxTargetExtent_.width, maxTargetExtent_.height);
    for (size_t i = 0; i < 3; ++i)
        caps.maxComputeWorkGroupCount[i] = maxComputeGroups_[i];
    return caps;
}

VkRenderPass RenderDeviceVulkan::GetRenderPass(VkFormat colorFormat, VkFormat depthFormat)
{
    const auto key = std::make_pair(colorFormat, depthFormat);
    if (const auto found = renderPasses_.find(key); found != renderPasses_.end())
        return found->second;
    std::array<VkAttachmentDescription, 2> attachments{};
    uint32 count = 0;
    VkAttachmentReference colorRef{};
    VkAttachmentReference depthRef{};
    if (colorFormat != VK_FORMAT_UNDEFINED)
    {
        auto& att = attachments[count];
        att.format = colorFormat;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorRef = {count++, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    }
    if (depthFormat != VK_FORMAT_UNDEFINED)
    {
        auto& att = attachments[count];
        att.format = depthFormat;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = att.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depthRef = {count++, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    }
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = colorFormat != VK_FORMAT_UNDEFINED ? 1u : 0u;
    subpass.pColorAttachments = colorFormat != VK_FORMAT_UNDEFINED ? &colorRef : nullptr;
    subpass.pDepthStencilAttachment = depthFormat != VK_FORMAT_UNDEFINED ? &depthRef : nullptr;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = count;
    info.pAttachments = attachments.data();
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    VkRenderPass pass = VK_NULL_HANDLE;
    Check(vkCreateRenderPass(device_, &info, nullptr, &pass), "vkCreateRenderPass");
    renderPasses_.emplace(key, pass);
    return pass;
}

std::unique_ptr<RenderTargetVulkan> RenderDeviceVulkan::AllocateTarget(const RenderTarget::Desc& desc)
{
    const bool depth = desc.nUsage == Surface::USAGE_DEPTHSTENCIL &&
        (desc.nFormat == Surface::FMT_D32F || desc.nFormat == Surface::FMT_R32_TYPELESS ||
         desc.nFormat == Surface::FMT_D16 || desc.nFormat == Surface::FMT_D24S8);
    const bool color = desc.nUsage == Surface::USAGE_RENDERTARGET &&
        (desc.nFormat == Surface::FMT_R8G8B8A8 || desc.nFormat == Surface::FMT_R8G8B8A8_SRGB ||
         desc.nFormat == Surface::FMT_A16B16G16R16F || desc.nFormat == Surface::FMT_A32B32G32R32F ||
         desc.nFormat == Surface::FMT_R32F || desc.nFormat == Surface::FMT_R16F);
    if ((!depth && !color) || !desc.nWidth || !desc.nHeight || desc.nWidth > maxTargetExtent_.width ||
        desc.nHeight > maxTargetExtent_.height || desc.nMipLevels != 1 || desc.nDepth != 1 ||
        desc.bMultiSample || desc.bDynamic)
        return {};

    VkFormat format = MapVulkanFormat(desc.nFormat);
    if (format == VK_FORMAT_UNDEFINED)
        return {};
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(physical_, format, &props);
    const VkFormatFeatureFlags required = (depth ? VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT :
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if (depth && desc.nFormat == Surface::FMT_D24S8 && (props.optimalTilingFeatures & required) != required)
    {
        format = VK_FORMAT_D32_SFLOAT_S8_UINT;
        vkGetPhysicalDeviceFormatProperties(physical_, format, &props);
    }
    if ((props.optimalTilingFeatures & required) != required)
        return {};

    const VkImageUsageFlags usage = (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT :
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    auto storage = AllocateImage({desc.nWidth, desc.nHeight}, format, usage,
        depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
    return std::make_unique<RenderTargetVulkan>(desc, std::move(storage));
}

RenderTarget* RenderDeviceVulkan::CreateRenderTarget(const RenderTarget::Desc& desc)
{
    try
    {
        return AllocateTarget(desc).release();
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan render target creation: %s", e.what());
        return nullptr;
    }
}

std::unique_ptr<RenderTarget> RenderDeviceVulkan::CreateColorTarget(uint width, uint height, Surface::Format format)
{
    return std::unique_ptr<RenderTarget>(
        CreateRenderTarget({width, height, 1, 1, format, Surface::USAGE_RENDERTARGET, 0, 0}));
}

std::unique_ptr<RenderTarget> RenderDeviceVulkan::CreateDepthTarget(uint width, uint height, Surface::Format format)
{
    return std::unique_ptr<RenderTarget>(
        CreateRenderTarget({width, height, 1, 1, format, Surface::USAGE_DEPTHSTENCIL, 0, 0}));
}

std::unique_ptr<Framebuffer> RenderDeviceVulkan::CreateFramebuffer(RenderTargetVulkan* color, RenderTargetVulkan* depth)
{
    auto result = std::make_unique<Framebuffer>(device_);
    std::array<VkImageView, 2> views{};
    uint32 count = 0;
    VkFormat colorFormat = VK_FORMAT_UNDEFINED;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    if (color)
    {
        result->color = color->storage;
        views[count++] = result->color->view;
        colorFormat = result->color->format;
        extent = result->color->extent;
    }
    if (depth)
    {
        result->depth = depth->storage;
        views[count++] = result->depth->view;
        depthFormat = result->depth->format;
        if (!color)
            extent = result->depth->extent;
    }
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = GetRenderPass(colorFormat, depthFormat);
    info.attachmentCount = count;
    info.pAttachments = views.data();
    info.width = extent.width;
    info.height = extent.height;
    info.layers = 1;
    Check(vkCreateFramebuffer(device_, &info, nullptr, &result->handle), "vkCreateFramebuffer");
    return result;
}

void RenderDeviceVulkan::CreateTargets(uint32 width, uint32 height)
{
    auto color = AllocateTarget({width, height, 1, 1, Surface::FMT_R8G8B8A8, Surface::USAGE_RENDERTARGET, 0, 0});
    auto depth = AllocateTarget({width, height, 1, 1, Surface::FMT_D32F, Surface::USAGE_DEPTHSTENCIL, 0, 0});
    if (!color || !depth)
        throw std::runtime_error("unsupported Vulkan framebuffer size");
    auto framebuffer = CreateFramebuffer(color.get(), depth.get());
    framebuffers_.clear();
    sampledTargets_.clear();
    streamingUploads_.clear();
    mainFramebuffer_ = std::move(framebuffer);
    mainColor_ = std::move(color);
    mainDepth_ = std::move(depth);
    output_.color = mainColor_.get();
    output_.depth = mainDepth_.get();
    extent_ = {width, height};
    SetViewport(0, 0, width, height);
}

bool RenderDeviceVulkan::ResizeFrameBuffer(uint width, uint height)
{
    if (!width || !height)
        return true;
    if (failed_ || !outputStack_.empty())
        return false;
    try
    {
        if (recording_)
        {
            EndOutputPass();
            Submit();
        }
        WaitForDeviceIdle(device_, "wait for Vulkan resize");
        Check(vkResetCommandBuffer(frame_, 0), "discard Vulkan frame before resize");
        frameTimingStage_ = 0;
        frameTimingReady_ = false;
        DestroySwapchain();
        CreateTargets(width, height);
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan resize: %s", e.what());
        return false;
    }
}

bool RenderDeviceVulkan::SetOutputTargets(RenderTarget* color, RenderTarget* depth)
{
    auto* nativeColor = dynamic_cast<RenderTargetVulkan*>(color);
    auto* nativeDepth = dynamic_cast<RenderTargetVulkan*>(depth);
    if ((!color && !depth) ||
        (color && (!nativeColor || nativeColor->GetDesc().nUsage != Surface::USAGE_RENDERTARGET ||
            nativeColor->storage->device != device_)) ||
        (depth && (!nativeDepth || nativeDepth->GetDesc().nUsage != Surface::USAGE_DEPTHSTENCIL ||
            nativeDepth->storage->device != device_)) ||
        (nativeColor && nativeDepth &&
            (nativeDepth->GetDesc().nWidth != nativeColor->GetDesc().nWidth ||
             nativeDepth->GetDesc().nHeight != nativeColor->GetDesc().nHeight)))
        return false;
    EndOutputPass();
    output_.color = nativeColor;
    output_.depth = nativeDepth;
    output_.passLabel.text[0] = 0;
    return true;
}

void RenderDeviceVulkan::SetRenderTarget(uint index, RenderTarget* color)
{
    if (index == 0)
        SetOutputTargets(color, output_.depth);
}

void RenderDeviceVulkan::SetDepthStencil(RenderTarget* depth)
{
    SetOutputTargets(output_.color, depth);
}

void RenderDeviceVulkan::SetRenderTarget(uint count, RenderTarget** colors, RenderTarget* depth)
{
    if (count == 0 && depth)
        SetOutputTargets(nullptr, depth);
    else if (count == 1 && colors)
        SetOutputTargets(colors[0], depth);
}

bool RenderDeviceVulkan::BeginRenderPass(const RenderPassDesc& desc)
{
    if (failed_)
        return false;
    auto* color = desc.colorTarget ? desc.colorTarget : (desc.useActiveColor ? output_.color : nullptr);
    auto* depth = desc.depthTarget ? desc.depthTarget : (desc.useActiveDepth ? output_.depth : nullptr);
    outputStack_.push_back(output_);
    if (!SetOutputTargets(color, depth))
    {
        outputStack_.pop_back();
        return false;
    }
    try
    {
        if (desc.resetBlendState)
        {
            output_.blendState = BlendDesc{};
            output_.blendFactor = Color::BLACK;
        }
        if (desc.overrideDepthStencil)
        {
            output_.depthState = desc.depthStencilDesc;
            output_.stencilRef = desc.stencilRef;
        }
        if (desc.viewportWidth && desc.viewportHeight)
            SetViewport(0, 0, desc.viewportWidth, desc.viewportHeight);
        BeginOutputPass(desc.debugName);
        const int mask = (desc.clearColor ? CLEAR_FRAME_BUFFER : 0) | (desc.clearDepth ? CLEAR_DEPTH_BUFFER : 0);
        ClearOutput(mask, desc.clearColorValue, desc.clearDepthValue);
        Profiler::Get().RecordRenderPass();
        RhiDebugTracker::Get().OnBeginRenderPass(desc, color, depth, extent_.width, extent_.height);
        return true;
    }
    catch (const std::exception& e)
    {
        output_ = outputStack_.back();
        outputStack_.pop_back();
        failed_ = true;
        GLog->Error("Vulkan render pass: %s", e.what());
        return false;
    }
}

void RenderDeviceVulkan::EndRenderPass()
{
    if (outputStack_.empty())
        return;
    EndOutputPass();
    output_ = outputStack_.back();
    outputStack_.pop_back();
    RhiDebugTracker::Get().OnEndRenderPass(*this);
}

void RenderDeviceVulkan::BeginLabel(VkCommandBuffer command, const char* name) const
{
    if (!beginLabel_) return;
    VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
    label.pLabelName = name && *name ? name : "Aurora";
    beginLabel_(command, &label);
}

void RenderDeviceVulkan::EndLabel(VkCommandBuffer command) const
{
    if (endLabel_) endLabel_(command);
}

void RenderDeviceVulkan::NameImage(ImageStorage& image, const char* pass, const char* role, uint32 index) const
{
    if (!setName_ || image.debugNamed) return;
    std::string name = std::string(pass) + "." + role;
    if (index) name += std::to_string(index);
    name += " " + std::to_string(image.extent.width) + "x" + std::to_string(image.extent.height);
    VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    info.objectType = VK_OBJECT_TYPE_IMAGE;
    static_assert(sizeof(info.objectHandle) == sizeof(image.image));
    std::memcpy(&info.objectHandle, &image.image, sizeof(image.image));
    info.pObjectName = name.c_str();
    image.debugNamed = setName_(device_, &info) == VK_SUCCESS;
}

void RenderDeviceVulkan::PushDebugGroup(const char* name)
{
    RhiDebugTracker::Get().OnPushDebugGroup(name);
    if (recording_) BeginLabel(frame_, name);
}

void RenderDeviceVulkan::PopDebugGroup()
{
    if (recording_) EndLabel(frame_);
    RhiDebugTracker::Get().OnPopDebugGroup();
}

RenderOutputStateSnapshot RenderDeviceVulkan::CaptureOutputState() const
{
    const auto& viewport = output_.viewport;
    RenderOutputStateSnapshot result{};
    result.handles[0] = reinterpret_cast<uintptr_t>(output_.color);
    result.handles[1] = reinterpret_cast<uintptr_t>(output_.depth);
    result.handles[2] = PackDepthState(output_.depthState);
    result.handles[3] = PackRasterState(output_.raster);
    result.handles[4] = PackBlendState(output_.blendState, output_.blendFactor);
    result.handles[5] = static_cast<uint64>(output_.stencilRef);
    result.viewport[0] = static_cast<float>(viewport.offset.x);
    result.viewport[1] = static_cast<float>(viewport.offset.y);
    result.viewport[2] = static_cast<float>(viewport.extent.width);
    result.viewport[3] = static_cast<float>(viewport.extent.height);
    result.viewport[5] = 1.0f;
    return result;
}

bool RenderDeviceVulkan::BeginCaptureQueries(VkCommandBuffer command, bool upload) noexcept
{
    if (!FrameCapture::Passes()) return false;
    if (!timestampBits_)
    {
        FrameCapture::GpuDropped(1);
        return false;
    }
    if (!capturePool_)
    {
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = CaptureSlots + 2;
        if (vkCreateQueryPool(device_, &info, nullptr, &capturePool_) != VK_SUCCESS)
        {
            capturePool_ = VK_NULL_HANDLE;
            FrameCapture::GpuDropped(1);
            return false;
        }
    }
    const uint32 first = upload ? CaptureSlots : 0u;
    vkCmdResetQueryPool(command, capturePool_, first, upload ? 2u : CaptureSlots);
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, capturePool_, first);
    return true;
}

void RenderDeviceVulkan::CaptureBoundary(const char* name) noexcept
{
    if (!captureCount_) return;
    if (captureCount_ >= CaptureSlots)
    {
        FrameCapture::GpuDropped(1);
        return;
    }
    captureLabels_[captureCount_].Set(name);
    vkCmdWriteTimestamp(frame_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, capturePool_, captureCount_++);
}

void RenderDeviceVulkan::ReadCaptureQueries(uint32 first, uint32 count, const char* uploadName) noexcept
{
    // The normal submission fence (or the upload wait) has already completed.
    // No extra wait, pass break or submission is permitted for diagnostics.
    const uint32 id = ++captureSubmit_;
    std::array<uint64, CaptureSlots> ticks;
    if (vkGetQueryPoolResults(device_, capturePool_, first, count, sizeof(ticks),
            ticks.data(), sizeof(uint64), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
    {
        FrameCapture::GpuDropped(count - 1);
        return;
    }
    const uint64 mask = timestampBits_ < 64 ? (uint64{1} << timestampBits_) - 1 : ~uint64{0};
    for (uint32 i = 1; i < count; ++i)
    {
        const double ms = double((ticks[i] - ticks[i - 1]) & mask) * timestampPeriod_ / 1.e6;
        FrameCapture::Gpu(uploadName ? uploadName : captureLabels_[i].text, ms, id);
    }
}

void RenderDeviceVulkan::BeginFrame()
{
    if (recording_)
        return;
    Check(vkResetCommandBuffer(frame_, 0), "vkResetCommandBuffer");
    framebuffers_.clear();
    sampledTargets_.clear();
    streamingUploads_.clear();
    for (const auto pool : drawPools_) Check(vkResetDescriptorPool(device_, pool, 0), "reset Vulkan descriptor pool");
    poolIndex_ = 0;
    for (auto& page : uniformPages_) page.used = 0;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Check(vkBeginCommandBuffer(frame_, &begin), "vkBeginCommandBuffer");
    captureCount_ = BeginCaptureQueries(frame_, false) ? 1u : 0u;
    ++recordingSerial_;
    recording_ = true;
}

void RenderDeviceVulkan::BeginOutputPass(const char* label)
{
    if (activeFramebuffer_)
        return;
    BeginFrame();
    auto* color = output_.color;
    auto* depth = output_.depth;
    if (!color && !depth)
        throw std::runtime_error("Vulkan output pass has no color or depth target");
    const auto colorStorage = color ? color->storage : nullptr;
    const auto depthStorage = depth ? depth->storage : nullptr;
    auto* framebuffer = mainFramebuffer_.get();
    if (colorStorage != framebuffer->color || depthStorage != framebuffer->depth)
    {
        const auto found = std::find_if(framebuffers_.begin(), framebuffers_.end(), [&](const auto& entry) {
            return entry->color == colorStorage && entry->depth == depthStorage;
        });
        if (found == framebuffers_.end())
        {
            framebuffers_.push_back(CreateFramebuffer(color, depth));
            framebuffer = framebuffers_.back().get();
        }
        else
            framebuffer = found->get();
    }
    if (framebuffer->color)
        TransitionTarget(frame_, *framebuffer->color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (framebuffer->depth)
        TransitionTarget(frame_, *framebuffer->depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    const VkFormat colorFormat = framebuffer->color ? framebuffer->color->format : VK_FORMAT_UNDEFINED;
    const VkFormat depthFormat = framebuffer->depth ? framebuffer->depth->format : VK_FORMAT_UNDEFINED;
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = GetRenderPass(colorFormat, depthFormat);
    pass.framebuffer = framebuffer->handle;
    pass.renderArea.extent = framebuffer->color ? framebuffer->color->extent : framebuffer->depth->extent;
    if ((beginLabel_ || captureCount_) && label && *label) output_.passLabel.Set(label);
    if (captureCount_) CaptureBoundary("Barrier");
    const char* fallback = color == mainColor_.get() ? "MainOutput" : "Graphics";
    const char* name = output_.passLabel.text[0] ? output_.passLabel.text : fallback;
    if (colorStorage) NameImage(*colorStorage, color == mainColor_.get() ? "MainOutput" : name, "Color");
    if (depthStorage) NameImage(*depthStorage, depth == mainDepth_.get() ? "MainOutput" : name, "Depth");
    BeginLabel(frame_, name);
    vkCmdBeginRenderPass(frame_, &pass, VK_SUBPASS_CONTENTS_INLINE);
    activeFramebuffer_ = framebuffer;
}

void RenderDeviceVulkan::EndOutputPass()
{
    if (!activeFramebuffer_)
        return;
    vkCmdEndRenderPass(frame_);
    EndLabel(frame_);
    if (captureCount_)
    {
        const auto fallback = output_.color == mainColor_.get() ? "MainOutput" : "Graphics";
        CaptureBoundary(output_.passLabel.text[0] ? output_.passLabel.text : fallback);
    }
    // A direct UI pass has no logical parent to restore on the next frame.
    if (outputStack_.empty()) output_.passLabel.text[0] = 0;
    if (activeFramebuffer_->color)
        TransitionTarget(frame_, *activeFramebuffer_->color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (activeFramebuffer_->depth && (activeFramebuffer_->depth->usage & VK_IMAGE_USAGE_SAMPLED_BIT))
        TransitionTarget(frame_, *activeFramebuffer_->depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    activeFramebuffer_ = nullptr;
}

void RenderDeviceVulkan::ClearOutput(int mask, const Color& color, float depth)
{
    std::array<VkClearAttachment, 2> attachments{};
    uint32 count = 0;
    if ((mask & CLEAR_FRAME_BUFFER) && output_.color)
    {
        auto& attachment = attachments[count++];
        attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        attachment.clearValue.color = {{color.r, color.g, color.b, color.a}};
    }
    if ((mask & CLEAR_DEPTH_BUFFER) && output_.depth)
    {
        auto& attachment = attachments[count++];
        attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        attachment.clearValue.depthStencil = {depth, 0};
    }
    if (!count)
        return;
    const auto& desc = output_.color ? output_.color->GetDesc() : output_.depth->GetDesc();
    const VkClearRect area{{{0, 0}, {desc.nWidth, desc.nHeight}}, 0, 1};
    vkCmdClearAttachments(frame_, count, attachments.data(), 1, &area);
}

void RenderDeviceVulkan::Clear(int mask, const Color& color, float depth, uint8)
{
    if (failed_)
        return;
    try
    {
        BeginOutputPass();
        ClearOutput(mask, color, depth);
    }
    catch (const std::exception& e)
    {
        failed_ = true;
        GLog->Error("Vulkan clear: %s", e.what());
    }
}

void RenderDeviceVulkan::RetireExpiredPipelines()
{
    // The single frame fence has completed. Modules released by a scene
    // swap or cancellation can no longer produce draws with these serials.
    pipelines_.erase(std::remove_if(pipelines_.begin(), pipelines_.end(),
        [](const auto& pipeline) { return pipeline->Expired(); }), pipelines_.end());
    for (auto it = computePipelines_.begin(); it != computePipelines_.end(); )
    {
        if (it->second->Expired()) it = computePipelines_.erase(it);
        else ++it;
    }
}

VkResult RenderDeviceVulkan::Submit(VkSemaphore wait, VkSemaphore signal, const VkPresentInfoKHR* present)
{
    if (captureCount_) CaptureBoundary("Barrier");
    Check(vkEndCommandBuffer(frame_), "vkEndCommandBuffer");
    recording_ = false;
    frameTimingStage_ = 0;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = wait ? 1u : 0u;
    submit.pWaitSemaphores = &wait;
    submit.pWaitDstStageMask = &PresentTransferStage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &frame_;
    submit.signalSemaphoreCount = signal ? 1u : 0u;
    submit.pSignalSemaphores = &signal;
    Check(vkResetFences(device_, 1, &fence_), "reset Vulkan frame fence");
    const bool capture = FrameCapture::Active();
    auto begin = capture ? FrameCapture::NowNs() : 0;
    const auto submitted = vkQueueSubmit(queue_, 1, &submit, fence_);
    if (capture) FrameCapture::Cpu("Vk.Submit", begin);
    Check(submitted, "vkQueueSubmit");

    // The presentation engine already waits on this image's renderFinished semaphore.
    // Always wait for the submission before checking even a failed early present:
    // buffers, descriptors and any replaced resources still have a single owner frame.
    const auto queuePresent = [&] {
        const auto start = capture ? FrameCapture::NowNs() : 0;
        const auto result = vkQueuePresentKHR(queue_, present);
        if (capture) FrameCapture::Cpu("Vk.Present", start);
        return result;
    };
    const bool presentEarly = IsMobileRender();
    auto status = (present && presentEarly) ? queuePresent() : VK_SUCCESS;
    begin = capture ? FrameCapture::NowNs() : 0;
    const auto waited = vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX);
    if (capture) FrameCapture::Cpu("Vk.WaitFence", begin);
    Check(waited, "wait for Vulkan frame");
    RetireExpiredPipelines();
    submittedInterval_=intervalSerial_;
    framebuffers_.clear();
    sampledTargets_.clear();
    streamingUploads_.clear();
    if (present && !presentEarly) status = queuePresent();
    if (captureCount_)
    {
        ReadCaptureQueries(0, captureCount_);
        captureCount_ = 0;
    }
    return status;
}

void RenderDeviceVulkan::MarkFrameStage(uint32 stage)
{
    if (failed_ || !timestampBits_ || stage > 3)
        return;
    try
    {
        if (!stage)
        {
            if (!frameStamps_)
            {
                VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                info.queryType = VK_QUERY_TYPE_TIMESTAMP;
                info.queryCount = 4;
                Check(vkCreateQueryPool(device_, &info, nullptr, &frameStamps_), "create frame timestamps");
            }
            BeginFrame();
            EndOutputPass();
            vkCmdResetQueryPool(frame_, frameStamps_, 0, 4);
            frameTimingReady_ = false;
            vkCmdWriteTimestamp(frame_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, frameStamps_, 0);
            frameTimingStage_ = 1;
            return;
        }
        if (!recording_ || stage != frameTimingStage_)
        {
            frameTimingStage_ = 0;
            return;
        }
        vkCmdWriteTimestamp(frame_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, frameStamps_, stage);
        if (stage == 3)
        {
            frameTimingReady_ = true;
            frameTimingStage_ = 0;
        }
        else
            frameTimingStage_ = stage + 1;
    }
    catch (const std::exception& e)
    {
        frameTimingStage_ = 0;
        GLog->Error("Vulkan timestamp: %s", e.what());
    }
}

bool RenderDeviceVulkan::GetFrameStageTimes(std::array<double, 3>& times)
{
    if (!frameStamps_ || !frameTimingReady_ || recording_)
        return false;
    std::array<uint64, 4> stamps{};
    if (vkGetQueryPoolResults(device_, frameStamps_, 0, 4, sizeof(stamps), stamps.data(),
        sizeof(uint64), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
        return false;
    frameTimingReady_ = false;
    const uint64 mask = timestampBits_ < 64 ? (uint64{1} << timestampBits_) - 1 : ~uint64{0};
    for (size_t i = 0; i < times.size(); ++i)
        times[i] = double((stamps[i + 1] - stamps[i]) & mask) * timestampPeriod_ / 1.0e6;
    return true;
}

uint64 RenderDeviceVulkan::BeginGpuInterval()
{
    if (failed_ || !timestampBits_) return 0;
    if (!intervalPool_)
    {
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType=VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount=IntervalCount*2;
        if (vkCreateQueryPool(device_,&info,nullptr,&intervalPool_)!=VK_SUCCESS) return 0;
    }
    BeginFrame();
    EndOutputPass();
    const auto index=uint32(++intervalSerial_%IntervalCount)*2;
    vkCmdResetQueryPool(frame_,intervalPool_,index,2);
    vkCmdWriteTimestamp(frame_,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,intervalPool_,index);
    return intervalSerial_;
}
void RenderDeviceVulkan::EndGpuInterval(uint64 id)
{
    if (!id || id!=intervalSerial_ || !recording_) return;
    vkCmdWriteTimestamp(frame_,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,intervalPool_,uint32(id%IntervalCount)*2+1);
}
bool RenderDeviceVulkan::TryGpuInterval(uint64 id,double& ms)
{
    ms=-1;
    if (!id || !intervalPool_ || intervalSerial_-id>=IntervalCount) return true;
    // A reset recorded but not submitted still exposes the previous timestamps.
    if (id>submittedInterval_) return false;
    uint64 ticks[2]{};
    auto status=vkGetQueryPoolResults(device_,intervalPool_,uint32(id%IntervalCount)*2,2,
        sizeof(ticks),ticks,sizeof(uint64),VK_QUERY_RESULT_64_BIT);
    // submittedInterval_ advances only after the fence completes. An
    // interval split by an explicit readback can lack its closing stamp.
    // No later submit can finish this token. Retire it as invalid (ms=-1).
    if (status==VK_NOT_READY) return true;
    const uint64 mask=timestampBits_<64?(uint64{1}<<timestampBits_)-1:~uint64{0};
    if (status==VK_SUCCESS) ms=double((ticks[1]-ticks[0])&mask)*timestampPeriod_/1.e6;
    return true;
}

bool RenderDeviceVulkan::FinishFrame()
{
    if (failed_ || !outputStack_.empty())
        return false;
    try
    {
        EndOutputPass();
        if (recording_)
            Submit();
        else
            RetireExpiredPipelines(); // Synchronous compute-only resource frame.
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan frame completion: %s", e.what());
        return false;
    }
}

void RenderDeviceVulkan::DestroySwapchain()
{
    for (const auto semaphore : renderFinished_)
        if (semaphore) vkDestroySemaphore(device_, semaphore, nullptr);
    renderFinished_.clear();
    if (imageAvailable_) vkDestroySemaphore(device_, imageAvailable_, nullptr);
    imageAvailable_ = VK_NULL_HANDLE;
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
    swapImages_.clear();
}

void RenderDeviceVulkan::CreateSwapchain()
{
    VkSurfaceCapabilitiesKHR capabilities{};
    Check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &capabilities), "query Vulkan surface");
    constexpr auto swapUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if ((capabilities.supportedUsageFlags & swapUsage) != swapUsage)
        throw std::runtime_error("Vulkan surface cannot receive the rendered image");
    uint32 count = 0;
    Check(vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &count, nullptr), "query Vulkan surface formats");
    std::vector<VkSurfaceFormatKHR> formats(count);
    Check(vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &count, formats.data()), "query Vulkan surface formats");
    const auto format = std::find_if(formats.begin(), formats.end(), [](const auto& candidate) {
        return candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
            (candidate.format == ColorFormat || candidate.format == VK_FORMAT_B8G8R8A8_UNORM ||
             candidate.format == VK_FORMAT_UNDEFINED);
    });
    if (format == formats.end())
        throw std::runtime_error("Vulkan surface has no 8-bit UNORM format");
    swapExtent_ = capabilities.currentExtent;
    if (swapExtent_.width == UINT32_MAX)
    {
        swapExtent_.width = std::clamp(extent_.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
        swapExtent_.height = std::clamp(extent_.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
    }
    if (!swapExtent_.width || !swapExtent_.height)
        return;
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = surface_;
    info.minImageCount = (std::max)(2u, capabilities.minImageCount);
    if (capabilities.maxImageCount)
        info.minImageCount = (std::min)(info.minImageCount, capabilities.maxImageCount);
    info.imageFormat = format->format == VK_FORMAT_UNDEFINED ? ColorFormat : format->format;
    info.imageColorSpace = format->colorSpace;
    info.imageExtent = swapExtent_;
    info.imageArrayLayers = 1;
    info.imageUsage = swapUsage;
    info.preTransform = capabilities.currentTransform;
    swapchainSuboptimalOk_ = false;
#if defined(__ANDROID__)
    if ((capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) &&
        capabilities.currentTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
    {
        info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        swapchainSuboptimalOk_ = true;
    }
    if (GLog)
    {
        GLog->Info("Vulkan swapchain: %ux%u fmt=%d currentTransform=0x%x preTransform=0x%x",
            swapExtent_.width, swapExtent_.height, static_cast<int>(info.imageFormat),
            static_cast<unsigned>(capabilities.currentTransform), static_cast<unsigned>(info.preTransform));
    }
#endif
    constexpr VkCompositeAlphaFlagBitsKHR alphaModes[]{VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR};
    for (const auto alpha : alphaModes)
    {
        if (capabilities.supportedCompositeAlpha & alpha)
        {
            info.compositeAlpha = alpha;
            break;
        }
    }
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
#if defined(_WIN32)
    if (!PresentVSyncEnabled())
    {
        uint32 modeCount = 0;
        Check(vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &modeCount, nullptr),
            "query Vulkan present modes");
        std::vector<VkPresentModeKHR> modes(modeCount);
        Check(vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &modeCount, modes.data()),
            "enumerate Vulkan present modes");
        modes.resize(modeCount);
        if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end())
        {
            info.presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
            if (GLog) GLog->Info("Presentation mode: Vulkan immediate");
        }
        else if (GLog) GLog->Warning("Immediate presentation unavailable, keeping Vulkan FIFO");
    }
#endif
    info.clipped = VK_TRUE;
    VkFormatProperties src{}, dst{};
    vkGetPhysicalDeviceFormatProperties(physical_, ColorFormat, &src);
    vkGetPhysicalDeviceFormatProperties(physical_, info.imageFormat, &dst);
    if (!(src.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
        !(dst.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT))
        throw std::runtime_error("Vulkan surface format cannot blit the preview color target");
    Check(vkCreateSwapchainKHR(device_, &info, nullptr, &swapchain_), "vkCreateSwapchainKHR");
    Check(vkGetSwapchainImagesKHR(device_, swapchain_, &count, nullptr), "get Vulkan swapchain images");
    swapImages_.resize(count);
    Check(vkGetSwapchainImagesKHR(device_, swapchain_, &count, swapImages_.data()), "get Vulkan swapchain images");
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    Check(vkCreateSemaphore(device_, &semaphore, nullptr, &imageAvailable_), "create Vulkan acquire semaphore");
    renderFinished_.resize(count, VK_NULL_HANDLE);
    for (auto& item : renderFinished_)
        Check(vkCreateSemaphore(device_, &semaphore, nullptr, &item), "create Vulkan present semaphore");
}

bool RenderDeviceVulkan::Present()
{
    const bool capture = FrameCapture::Active();
    if (failed_ || !outputStack_.empty())
    {
        if (capture) FrameCapture::Present("failed");
        return false;
    }
    try
    {
        if (!recording_)
            BeginFrame();
        EndOutputPass();
        if (!swapchain_) CreateSwapchain();
        const auto skip = [&](bool rebuild) {
            ++presentation_.skipped;
            Submit();
            if (rebuild)
            {
                WaitForDeviceIdle(device_, "wait before Vulkan swapchain replacement");
                DestroySwapchain();
            }
            if (capture) FrameCapture::Present("skipped");
            return true;
        };
        if (!swapchain_) return skip(false);
        uint32 index = 0;
        constexpr uint64 acquireTimeoutNs = 16000000;
        const auto begin = capture ? FrameCapture::NowNs() : 0;
        const auto acquire = vkAcquireNextImageKHR(device_, swapchain_, acquireTimeoutNs,
            imageAvailable_, VK_NULL_HANDLE, &index);
        if (capture) FrameCapture::Cpu("Vk.Acquire", begin);
        if (acquire == VK_TIMEOUT || acquire == VK_NOT_READY) return skip(false);
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR) return skip(true);
        if (acquire != VK_SUBOPTIMAL_KHR) Check(acquire, "vkAcquireNextImageKHR");
        const auto image = swapImages_[index];
        TransitionTarget(frame_, *mainColor_->storage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        // The layout transition itself must wait for the acquire semaphore.
        ImageBarrier(frame_, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            PresentTransferStage, PresentTransferStage, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32>(extent_.width), static_cast<int32>(extent_.height), 1};
        blit.dstOffsets[1] = {static_cast<int32>(swapExtent_.width), static_cast<int32>(swapExtent_.height), 1};
        if (captureCount_) CaptureBoundary("Barrier");
        vkCmdBlitImage(frame_, mainColor_->storage->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        if (captureCount_) CaptureBoundary("PresentBlit");
        ImageBarrier(frame_, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &renderFinished_[index];
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain_;
        present.pImageIndices = &index;
        const auto status = Submit(imageAvailable_, renderFinished_[index], &present);
        const bool queued = status == VK_SUCCESS || status == VK_SUBOPTIMAL_KHR;
        if (queued)
            ++presentation_.queued;
        else
            ++presentation_.skipped;
        const bool suboptimalRebuild = !swapchainSuboptimalOk_ &&
            (status == VK_SUBOPTIMAL_KHR || acquire == VK_SUBOPTIMAL_KHR);
        if (!queued && status != VK_ERROR_OUT_OF_DATE_KHR) Check(status, "vkQueuePresentKHR");
        if (status == VK_ERROR_OUT_OF_DATE_KHR || suboptimalRebuild)
        {
            WaitForDeviceIdle(device_, "wait before Vulkan swapchain replacement");
            DestroySwapchain();
        }
        if (capture) FrameCapture::Present(queued ? "queued" : "skipped");
        return true;
    }
    catch (const std::exception& e)
    {
        if (capture) FrameCapture::Present("failed");
        failed_ = true;
        GLog->Error("Vulkan present: %s", e.what());
        return false;
    }
}

bool RenderDeviceVulkan::Capture(FramePixels& frame)
{
    if (failed_ || !outputStack_.empty())
        return false;
    try
    {
        const auto size = static_cast<VkDeviceSize>(extent_.width) * extent_.height * 4;
        auto readback = AllocateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, HostMemory);
        if (!recording_)
            BeginFrame();
        EndOutputPass();
        TransitionTarget(frame_, *mainColor_->storage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {extent_.width, extent_.height, 1};
        vkCmdCopyImageToBuffer(frame_, mainColor_->storage->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            readback->buffer, 1, &copy);
        VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = readback->buffer;
        barrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(frame_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
            0, nullptr, 1, &barrier, 0, nullptr);
        Submit();
        const auto* data = static_cast<const uint8*>(readback->mapped);
        frame.width = extent_.width;
        frame.height = extent_.height;
        frame.rgba.assign(data, data + static_cast<size_t>(size));
        return true;
    }
    catch (const std::exception& e)
    {
        failed_ = true;
        GLog->Error("Vulkan frame capture: %s", e.what());
        return false;
    }
}

} // namespace VulkanDetail

IRenderDevice* CreateVulkanDevice(CScreen* screen)
{
    try
    {
        auto device = std::make_unique<VulkanDetail::RenderDeviceVulkan>();
        device->Initialize(*screen);
        GRenderDevice = device.release();
        GActiveRendererType = RendererType::Vulkan;
        return GRenderDevice;
    }
    catch (const std::exception& e)
    {
        GLog->Error("CreateDevice: %s", e.what());
        return nullptr;
    }
}

bool ReadVulkanFrame(FramePixels& frame) { return VulkanDetail::VulkanDevice().Capture(frame); }
bool EnableVulkanGui(CScreen* screen) { return VulkanDetail::VulkanDevice().EnableGui(screen); }
void VulkanGuiNewFrame() { VulkanDetail::VulkanDevice().GuiStartFrame(); }
void VulkanGuiRender() { VulkanDetail::VulkanDevice().GuiDraw(); }
void VulkanGuiCleanup() { VulkanDetail::VulkanDevice().GuiEnd(); }

} // namespace Aurora
