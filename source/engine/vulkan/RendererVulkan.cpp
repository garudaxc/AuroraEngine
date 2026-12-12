#include "vulkan/VulkanRenderer.h"
#include "vulkan/VulkanShaderReflection.h"
#include "Core/Log.h"
#include "PlatformWin.h"
#include "Render/Renderer.h"
#include "imgui.h"
#include "imgui_impl_vulkan.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace Aurora
{
namespace
{

constexpr auto ColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto DepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr auto HostMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

void Check(VkResult result, const char* operation)
{
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(operation) + " failed (" + std::to_string(result) + ")");
}

struct BufferStorage
{
    explicit BufferStorage(VkDevice device) : device(device) {}
    ~BufferStorage()
    {
        if (mapped) vkUnmapMemory(device, memory);
        if (buffer) vkDestroyBuffer(device, buffer, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
    }
    VkDevice device;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
};

struct ImageStorage
{
    explicit ImageStorage(VkDevice device) : device(device) {}
    ~ImageStorage()
    {
        if (view) vkDestroyImageView(device, view, nullptr);
        if (image) vkDestroyImage(device, image, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
    }
    VkDevice device;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};

struct TextureVulkan final : Texture
{
    TextureVulkan(const Desc& desc, std::unique_ptr<ImageStorage> image) : Texture(desc), storage(std::move(image)) {}
    std::unique_ptr<ImageStorage> storage;
};

struct BufferVulkan final : GPUBuffer
{
    explicit BufferVulkan(const GPUBufferDesc& desc) : GPUBuffer(desc) {}
    std::unique_ptr<BufferStorage> storage;
    std::vector<uint8> uniformBytes;
};

struct GeometryVulkan final : CGPUGeometryBuffer
{
    GPUBuffer* GetVertexBuffer() override { return vertices.get(); }
    const GPUBuffer* GetVertexBuffer() const override { return vertices.get(); }
    std::unique_ptr<GPUBuffer> vertices, indices;
    uint32 indexCount = 0;
    VkIndexType indexType = VK_INDEX_TYPE_UINT32;
};

struct ShaderVulkan final : GPUShaderObject
{
    explicit ShaderVulkan(VkDevice device) : device(device) {}
    ~ShaderVulkan() override { if (module) vkDestroyShaderModule(device, module, nullptr); }
    VkDevice device;
    VkShaderModule module = VK_NULL_HANDLE;
    VulkanShaderReflection reflection;
    uint64 serial = 0;
};

struct VertexInput
{
    uint32 stride = 0;
    std::vector<VkVertexInputAttributeDescription> fields;
    bool operator==(const VertexInput& rhs) const
    {
        return stride == rhs.stride && fields.size() == rhs.fields.size() &&
            std::equal(fields.begin(), fields.end(), rhs.fields.begin(), [](const auto& a, const auto& b) {
                return a.location == b.location && a.format == b.format && a.offset == b.offset;
            });
    }
};

VertexInput DescribeVertex(const CVertexFactory& factory, const ShaderVulkan& shader)
{
    constexpr const char* semantics[]{"POSITION", "NORMAL", "COLOR", "TEXCOORD", "TANGENT",
        "BINORMAL", "BLENDINDICES", "BLENDWEIGHT"};
    constexpr VkFormat formats[]{
        VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT,
        VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16_UINT, VK_FORMAT_R32_UINT,
    };
    VertexInput result{factory.GetStride(), {}};
    uint32 offset = 0;
    for (const auto& item : factory.mVertexLayouts)
    {
        if (item.type >= std::size(formats) || item.usage >= std::size(semantics))
            throw std::runtime_error("unsupported Vulkan vertex attribute");
        const std::string name = semantics[item.usage];
        const auto indexed = name + std::to_string(item.usageIndex);
        const auto& inputs = shader.reflection.inputs;
        const auto found = std::find_if(inputs.begin(), inputs.end(), [&](const VulkanShaderInput& in) {
            return in.semantic == indexed || (!item.usageIndex && in.semantic == name);
        });
        if (found != inputs.end())
            result.fields.push_back({found->location, 0, formats[item.type], offset});
        offset += CGeometry::GetSizeOfType(static_cast<Vertex::ElemType>(item.type));
    }
    if (offset > result.stride || result.fields.size() != shader.reflection.inputs.size())
        throw std::runtime_error("vertex layout does not match SPIR-V inputs");
    return result;
}

struct Pipeline
{
    explicit Pipeline(VkDevice device) : device(device) {}
    ~Pipeline()
    {
        if (handle) vkDestroyPipeline(device, handle, nullptr);
        if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
        if (set) vkDestroyDescriptorSetLayout(device, set, nullptr);
    }
    VkDevice device;
    VkPipeline handle = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout set = VK_NULL_HANDLE;
    VertexInput input;
    RasterizerDesc raster;
    uint64 vertex = 0, pixel = 0;
};

struct Bindings
{
    std::map<uint32, const BufferVulkan*> uniforms;
    std::map<uint32, const TextureVulkan*> textures;
    std::map<uint32, SamplerDesc> samplers;
};

void ImageBarrier(VkCommandBuffer command, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
    VkPipelineStageFlags source, VkPipelineStageFlags destination, VkAccessFlags before, VkAccessFlags after)
{
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = before;
    barrier.dstAccessMask = after;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command, source, destination, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

class RenderDeviceVulkan final : public IRenderDevice
{
public:
    ~RenderDeviceVulkan() override;
    void Initialize(CScreen& screen);
    void PrepareForShutdown() noexcept override;
    void Shutdown() override { delete this; }
    uint64 GetDeviceGeneration() const override { return generation_; }
    bool Present() override;
    bool ResizeFrameBuffer(uint width, uint height) override;
    void Clear(int, const Color&, float, uint8) override;
    void GetFrameBufferSize(uint& width, uint& height) override { width = extent_.width; height = extent_.height; }
    void SetViewport(int x, int y, uint width, uint height) override { viewport_ = {{x, y}, {width, height}}; }
    bool SetRasterizerState(const RasterizerDesc& state) override
    {
        if (state.fillMode != FillMode::Solid) return false;
        raster_ = state;
        return true;
    }
    std::unique_ptr<Texture> CreateTexture2D(const Texture::Desc&, const Texture::InitialData&) override;
    std::unique_ptr<GPUBuffer> CreateBuffer(const GPUBufferDesc&, const void*) override;
    bool UpdateBuffer(GPUBuffer&, const void*, size_t) override;
    std::unique_ptr<CGPUGeometryBuffer> CreateGeometryBuffer(const CGeometry*, CVertexFactory*,
        const GeometryBufferDesc&) override;
    std::unique_ptr<GPUShaderObject> CreateShaderStage(ShaderStage, const std::string&, const void*, size_t) override;
    bool PrepareShaderLayout(const CVertexFactory&, const GPUShaderObject&) override;
    void BindVertexShader(GPUShaderObject* shader) override { vertex_ = dynamic_cast<ShaderVulkan*>(shader); }
    void BindPixelShader(GPUShaderObject* shader) override { pixel_ = dynamic_cast<ShaderVulkan*>(shader); }
    void BindConstantBuffer(ShaderStage stage, uint32 slot, const GPUBuffer* buffer) override
    {
        if (stage != ShaderStage::Compute)
            bindings_[static_cast<size_t>(stage)].uniforms[slot] = dynamic_cast<const BufferVulkan*>(buffer);
    }
    void BindShaderTexture(ShaderStage stage, uint32 slot, Texture* texture) override
    {
        if (stage != ShaderStage::Compute)
            bindings_[static_cast<size_t>(stage)].textures[slot] = dynamic_cast<const TextureVulkan*>(texture);
    }
    bool SetShaderSampler(ShaderStage stage, uint32 slot, const SamplerDesc* desc) override
    {
        if (stage == ShaderStage::Compute) return false;
        auto& samplers = bindings_[static_cast<size_t>(stage)].samplers;
        if (desc) samplers[slot] = *desc;
        else samplers.erase(slot);
        return true;
    }
    bool ExecuteShaderDraw(const RenderOperator&, const GPUShaderObject&) override;
    bool Capture(FramePixels& frame);
    bool EnableGui(HWND window);
    void GuiStartFrame();
    void GuiDraw();
    void GuiEnd();

    GPUShaderObject* CreateGPUShaderObject(const ShaderCode&, BaseShader*) override { return nullptr; }
    Texture* CreateTexture(File*) override { return nullptr; }
    Texture* CreateTexture(Texture::Type, const Texture::Desc&) override { return nullptr; }
    RenderTarget* CreateRenderTarget(const RenderTarget::Desc&) override { return nullptr; }
    RenderTarget* GetFrameBuffer() override { return nullptr; }
    RenderTarget* GetDepthStencil() override { return nullptr; }
    void SetRenderTarget(uint, RenderTarget*) override {}
    void SetDepthStencil(RenderTarget*) override {}
    void SetRenderTarget(uint, RenderTarget**, RenderTarget*) override {}
    void ExecuteOperator(const RenderOperator&) override {}
    Handle CreateShaderTextureBinding(GPUShaderObject*, const ShaderTextureBinding&) override { return -1; }
    void BindTexture(Handle, Texture*) override {}

private:
    void SelectDevice();
    void CreatePass();
    void CreateTargets(uint32 width, uint32 height);
    void CreateSwapchain();
    void DestroySwapchain();
    uint32 MemoryType(uint32 bits, VkMemoryPropertyFlags flags) const;
    std::unique_ptr<BufferStorage> AllocateBuffer(VkDeviceSize, VkBufferUsageFlags, VkMemoryPropertyFlags);
    std::unique_ptr<ImageStorage> AllocateImage(VkExtent2D, VkFormat, VkImageUsageFlags, VkImageAspectFlags);
    void BeginFrame(const Color&, float);
    void Submit(VkSemaphore wait = VK_NULL_HANDLE, VkSemaphore signal = VK_NULL_HANDLE);
    Pipeline& PreparePipeline(const CVertexFactory&, const ShaderVulkan&);
    VkDescriptorSet AllocateDrawSet(VkDescriptorSetLayout);
    VkDescriptorBufferInfo Snapshot(const BufferVulkan&);
    VkSampler GetSampler(const SamplerDesc&);
    void BindDrawDescriptors(const Pipeline&);
    void RebuildGuiRenderer();
    template<class Record> void Upload(Record&& record);

    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_{};
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32 family_ = 0;
    VkDeviceSize uniformAlignment_ = 1, maxUniformRange_ = 0;
    VkCommandPool commands_ = VK_NULL_HANDLE;
    VkCommandBuffer frame_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkRenderPass pass_ = VK_NULL_HANDLE;
    VkFramebuffer framebuffer_ = VK_NULL_HANDLE;
    std::unique_ptr<ImageStorage> color_, depth_;
    VkExtent2D extent_{}, swapExtent_{};
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkSemaphore imageAvailable_ = VK_NULL_HANDLE;
    std::vector<VkImage> swapImages_;
    std::vector<VkSemaphore> renderFinished_;
    bool insidePass_ = false;
    bool failed_ = false;
    uint64 generation_ = 0, shaderSerial_ = 0;
    VkRect2D viewport_{};
    RasterizerDesc raster_;
    ShaderVulkan* vertex_ = nullptr;
    ShaderVulkan* pixel_ = nullptr;
    std::array<Bindings, 2> bindings_;
    std::vector<std::unique_ptr<Pipeline>> pipelines_;
    std::vector<VkDescriptorPool> drawPools_;
    size_t poolIndex_ = 0;
    struct UniformPage
    {
        std::unique_ptr<BufferStorage> buffer;
        VkDeviceSize size;
        VkDeviceSize used = 0;
    };
    std::vector<UniformPage> uniformPages_;
    std::vector<std::pair<SamplerDesc, VkSampler>> samplers_;
    std::unique_ptr<Texture> fallbackTexture_;
    VkDescriptorPool guiPool_ = VK_NULL_HANDLE;
    ImGuiContext* gui_ = nullptr;
    bool guiRendererReady_ = false;
};


void RenderDeviceVulkan::Initialize(CScreen& screen)
{
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "GaEngine";
    app.apiVersion = VK_API_VERSION_1_1;
    const char* instanceExtensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo instance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance.pApplicationInfo = &app;
    instance.enabledExtensionCount = static_cast<uint32>(std::size(instanceExtensions));
    instance.ppEnabledExtensionNames = instanceExtensions;
    Check(vkCreateInstance(&instance, nullptr, &instance_), "vkCreateInstance (Vulkan 1.1)");
    VkWin32SurfaceCreateInfoKHR surface{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    surface.hinstance = GetModuleHandleW(nullptr);
    surface.hwnd = GetHWNDFromScreen(&screen);
    Check(vkCreateWin32SurfaceKHR(instance_, &surface, nullptr, &surface_), "vkCreateWin32SurfaceKHR");
    SelectDevice();

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = family_;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char* extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device.queueCreateInfoCount = 1;
    device.pQueueCreateInfos = &queue;
    device.enabledExtensionCount = 1;
    device.ppEnabledExtensionNames = &extension;
    Check(vkCreateDevice(physical_, &device, nullptr, &device_), "vkCreateDevice");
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
    CreatePass();
    const auto size = screen.GetSize();
    CreateTargets(size.Width, size.Height);

    Texture::Desc texture{};
    texture.nWidth = texture.nHeight = texture.nDepth = texture.nMipLevels = 1;
    texture.nFormat = Surface::FMT_R8G8B8A8;
    constexpr uint32 white = 0xffffffff;
    fallbackTexture_ = CreateTexture2D(texture, {&white, sizeof(white), sizeof(white)});
    if (!fallbackTexture_)
        throw std::runtime_error("cannot create Vulkan fallback texture");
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
        for (uint32 i = 0; i < queues; ++i)
        {
            VkBool32 present = VK_FALSE;
            Check(vkGetPhysicalDeviceSurfaceSupportKHR(physical, i, surface_, &present), "query Vulkan present support");
            if (!present || !(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                continue;
            physical_ = physical;
            family_ = i;
            uniformAlignment_ = (std::max)(VkDeviceSize{1}, properties.limits.minUniformBufferOffsetAlignment);
            maxUniformRange_ = properties.limits.maxUniformBufferRange;
            GLog->Info("Vulkan device: %s (API %u.%u.%u)", properties.deviceName,
                VK_API_VERSION_MAJOR(properties.apiVersion), VK_API_VERSION_MINOR(properties.apiVersion),
                VK_API_VERSION_PATCH(properties.apiVersion));
            return;
        }
    }
    throw std::runtime_error("no Vulkan 1.1 device with a graphics/present queue and VK_KHR_swapchain");
}

void RenderDeviceVulkan::PrepareForShutdown() noexcept
{
    if (device_ && vkDeviceWaitIdle(device_) == VK_SUCCESS && frame_)
    {
        // A failed draw or capture can leave an unsubmitted frame referencing Viewer resources.
        vkResetCommandBuffer(frame_, 0);
        insidePass_ = false;
    }
}

RenderDeviceVulkan::~RenderDeviceVulkan()
{
    if (device_)
    {
        PrepareForShutdown();
        GuiEnd();
        DestroySwapchain();
        pipelines_.clear();
        for (const auto pool : drawPools_) vkDestroyDescriptorPool(device_, pool, nullptr);
        for (const auto& sampler : samplers_) vkDestroySampler(device_, sampler.second, nullptr);
        fallbackTexture_.reset();
        uniformPages_.clear();
        if (framebuffer_) vkDestroyFramebuffer(device_, framebuffer_, nullptr);
        color_.reset();
        depth_.reset();
        if (pass_) vkDestroyRenderPass(device_, pass_, nullptr);
        if (fence_) vkDestroyFence(device_, fence_, nullptr);
        if (commands_) vkDestroyCommandPool(device_, commands_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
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
    auto result = std::make_unique<BufferStorage>(device_);
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    Check(vkCreateBuffer(device_, &info, nullptr, &result->buffer), "vkCreateBuffer");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, result->buffer, &requirements);
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = MemoryType(requirements.memoryTypeBits, properties);
    Check(vkAllocateMemory(device_, &allocation, nullptr, &result->memory), "allocate Vulkan buffer memory");
    Check(vkBindBufferMemory(device_, result->buffer, result->memory, 0), "vkBindBufferMemory");
    if (properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
        Check(vkMapMemory(device_, result->memory, 0, VK_WHOLE_SIZE, 0, &result->mapped), "vkMapMemory");
    return result;
}

std::unique_ptr<ImageStorage> RenderDeviceVulkan::AllocateImage(VkExtent2D size, VkFormat format,
    VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
    auto result = std::make_unique<ImageStorage>(device_);
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {size.width, size.height, 1};
    info.mipLevels = info.arrayLayers = 1;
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
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {aspect, 0, 1, 0, 1};
    Check(vkCreateImageView(device_, &view, nullptr, &result->view), "vkCreateImageView");
    return result;
}

void RenderDeviceVulkan::CreatePass()
{
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = ColorFormat;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    attachments[1] = attachments[0];
    attachments[1].format = DepthFormat;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    subpass.pDepthStencilAttachment = &depth;
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = dependencies[0].dstStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = 2;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    Check(vkCreateRenderPass(device_, &info, nullptr, &pass_), "vkCreateRenderPass");
}

void RenderDeviceVulkan::CreateTargets(uint32 width, uint32 height)
{
    const VkExtent2D size{width, height};
    auto color = AllocateImage(size, ColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_IMAGE_ASPECT_COLOR_BIT);
    auto depth = AllocateImage(size, DepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    const VkImageView views[]{color->view, depth->view};
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = pass_;
    info.attachmentCount = 2;
    info.pAttachments = views;
    info.width = width;
    info.height = height;
    info.layers = 1;
    VkFramebuffer next = VK_NULL_HANDLE;
    Check(vkCreateFramebuffer(device_, &info, nullptr, &next), "vkCreateFramebuffer");
    if (framebuffer_) vkDestroyFramebuffer(device_, framebuffer_, nullptr);
    framebuffer_ = next;
    color_ = std::move(color);
    depth_ = std::move(depth);
    extent_ = size;
    SetViewport(0, 0, width, height);
}

bool RenderDeviceVulkan::ResizeFrameBuffer(uint width, uint height)
{
    if (!width || !height)
        return true;
    try
    {
        Check(vkDeviceWaitIdle(device_), "wait for Vulkan resize");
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

void RenderDeviceVulkan::BeginFrame(const Color& color, float depth)
{
    for (const auto pool : drawPools_) Check(vkResetDescriptorPool(device_, pool, 0), "reset Vulkan descriptor pool");
    poolIndex_ = 0;
    for (auto& page : uniformPages_) page.used = 0;
    Check(vkResetCommandBuffer(frame_, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Check(vkBeginCommandBuffer(frame_, &begin), "vkBeginCommandBuffer");
    VkClearValue values[2]{};
    values[0].color = {{color.r, color.g, color.b, color.a}};
    values[1].depthStencil = {depth, 0};
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = pass_;
    pass.framebuffer = framebuffer_;
    pass.renderArea.extent = extent_;
    pass.clearValueCount = 2;
    pass.pClearValues = values;
    vkCmdBeginRenderPass(frame_, &pass, VK_SUBPASS_CONTENTS_INLINE);
    insidePass_ = true;
}

void RenderDeviceVulkan::Clear(int mask, const Color& color, float depth, uint8)
{
    if (failed_)
        return;
    try
    {
        if (!insidePass_)
        {
            BeginFrame(color, depth);
            return;
        }
        std::array<VkClearAttachment, 2> attachments{};
        uint32 count = 0;
        if (mask & CLEAR_FRAME_BUFFER)
        {
            auto& attachment = attachments[count++];
            attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            attachment.clearValue.color = {{color.r, color.g, color.b, color.a}};
        }
        if (mask & CLEAR_DEPTH_BUFFER)
        {
            auto& attachment = attachments[count++];
            attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            attachment.clearValue.depthStencil = {depth, 0};
        }
        const VkClearRect area{{{0, 0}, extent_}, 0, 1};
        if (count)
            vkCmdClearAttachments(frame_, count, attachments.data(), 1, &area);
    }
    catch (const std::exception& e)
    {
        failed_ = true;
        GLog->Error("Vulkan clear: %s", e.what());
    }
}

void RenderDeviceVulkan::Submit(VkSemaphore wait, VkSemaphore signal)
{
    Check(vkEndCommandBuffer(frame_), "vkEndCommandBuffer");
    const VkPipelineStageFlags waitAt = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = wait ? 1u : 0u;
    submit.pWaitSemaphores = &wait;
    submit.pWaitDstStageMask = &waitAt;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &frame_;
    submit.signalSemaphoreCount = signal ? 1u : 0u;
    submit.pSignalSemaphores = &signal;
    Check(vkResetFences(device_, 1, &fence_), "reset Vulkan frame fence");
    Check(vkQueueSubmit(queue_, 1, &submit, fence_), "vkQueueSubmit");
    // Viewer resources can be replaced on the next update. The first backend has one frame in flight.
    Check(vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX), "wait for Vulkan frame");
}

template<class Record>
void RenderDeviceVulkan::Upload(Record&& record)
{
    VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocation.commandPool = commands_;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocation.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    Check(vkAllocateCommandBuffers(device_, &allocation, &command), "allocate Vulkan upload command");
    try
    {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Check(vkBeginCommandBuffer(command, &begin), "begin Vulkan upload");
        record(command);
        Check(vkEndCommandBuffer(command), "end Vulkan upload");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        Check(vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE), "submit Vulkan upload");
        Check(vkQueueWaitIdle(queue_), "wait for Vulkan upload");
    }
    catch (...)
    {
        vkFreeCommandBuffers(device_, commands_, 1, &command);
        throw;
    }
    vkFreeCommandBuffers(device_, commands_, 1, &command);
}


std::unique_ptr<Texture> RenderDeviceVulkan::CreateTexture2D(const Texture::Desc& desc,
    const Texture::InitialData& initial)
{
    if ((desc.nFormat != Surface::FMT_R8G8B8A8 && desc.nFormat != Surface::FMT_R8G8B8A8_SRGB) ||
        desc.nMipLevels != 1 || !initial.pixels || !desc.nWidth || !desc.nHeight)
        return {};
    const auto row = static_cast<size_t>(desc.nWidth) * 4;
    if (initial.rowPitch < row || initial.size < row ||
        (initial.size - row) / initial.rowPitch < desc.nHeight - 1)
        return {};
    try
    {
        const VkExtent2D size{desc.nWidth, desc.nHeight};
        const auto format = desc.nFormat == Surface::FMT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_SRGB : ColorFormat;
        auto image = AllocateImage(size, format, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);
        auto staging = AllocateBuffer(row * size.height, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, HostMemory);
        for (uint32 y = 0; y < size.height; ++y)
            std::memcpy(static_cast<uint8*>(staging->mapped) + y * row,
                static_cast<const uint8*>(initial.pixels) + static_cast<size_t>(y) * initial.rowPitch, row);
        Upload([&](VkCommandBuffer command) {
            ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {size.width, size.height, 1};
            vkCmdCopyBufferToImage(command, staging->buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        });
        return std::make_unique<TextureVulkan>(desc, std::move(image));
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan texture upload: %s", e.what());
        return {};
    }
}

std::unique_ptr<GPUBuffer> RenderDeviceVulkan::CreateBuffer(const GPUBufferDesc& desc, const void* initial)
{
    if (!desc.byteSize)
        return {};
    try
    {
        auto result = std::make_unique<BufferVulkan>(desc);
        if (desc.bindFlags == GPU_BUFFER_BIND_CONSTANT)
        {
            if (desc.byteSize > maxUniformRange_) return {};
            result->uniformBytes.resize(desc.byteSize);
            if (initial) std::memcpy(result->uniformBytes.data(), initial, desc.byteSize);
        }
        else
        {
            VkBufferUsageFlags usage = 0;
            if (desc.bindFlags == GPU_BUFFER_BIND_VERTEX) usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            if (desc.bindFlags == GPU_BUFFER_BIND_INDEX) usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
            if (!usage || !initial) return {};
            result->storage = AllocateBuffer(desc.byteSize, usage, HostMemory);
            std::memcpy(result->storage->mapped, initial, desc.byteSize);
        }
        return result;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan buffer creation: %s", e.what());
        return {};
    }
}

bool RenderDeviceVulkan::UpdateBuffer(GPUBuffer& buffer, const void* bytes, size_t size)
{
    auto* native = dynamic_cast<BufferVulkan*>(&buffer);
    if (!native || !bytes || native->uniformBytes.empty() || size != native->uniformBytes.size())
        return false;
    std::memcpy(native->uniformBytes.data(), bytes, size);
    return true;
}

std::unique_ptr<CGPUGeometryBuffer> RenderDeviceVulkan::CreateGeometryBuffer(const CGeometry* geometry,
    CVertexFactory* factory, const GeometryBufferDesc& layout)
{
    if (!geometry || !factory || layout.writableVertices)
        return {};
    vector<int8> vertices, indices;
    geometry->PrepareVertexData(vertices, factory->mVertexLayouts);
    geometry->PrepareIndexData(indices);
    const auto stride = geometry->GetIndexStride();
    if ((stride != 2 && stride != 4) || vertices.size() > UINT32_MAX || indices.size() > UINT32_MAX)
        return {};
    auto result = std::make_unique<GeometryVulkan>();
    result->vertices = CreateBuffer({static_cast<uint32>(vertices.size()), factory->GetStride(),
        GPUBufferUsage::Immutable, GPU_BUFFER_BIND_VERTEX}, vertices.data());
    result->indices = CreateBuffer({static_cast<uint32>(indices.size()), stride,
        GPUBufferUsage::Immutable, GPU_BUFFER_BIND_INDEX}, indices.data());
    if (!result->vertices || !result->indices)
        return {};
    result->indexCount = static_cast<uint32>(indices.size() / stride);
    result->indexType = stride == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    return result;
}

std::unique_ptr<GPUShaderObject> RenderDeviceVulkan::CreateShaderStage(ShaderStage stage, const std::string& label,
    const void* bytes, size_t size)
{
    try
    {
        if (!bytes || !size || size % sizeof(uint32)) return {};
        auto shader = std::make_unique<ShaderVulkan>(device_);
        shader->reflection = ReflectVulkanShader(bytes, size, stage);
        shader->serial = ++shaderSerial_;
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        std::vector<uint32> words(size / sizeof(uint32));
        std::memcpy(words.data(), bytes, size);
        info.codeSize = size;
        info.pCode = words.data();
        Check(vkCreateShaderModule(device_, &info, nullptr, &shader->module), "vkCreateShaderModule");
        return shader;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan shader %s: %s", label.c_str(), e.what());
        return {};
    }
}

bool RenderDeviceVulkan::PrepareShaderLayout(const CVertexFactory& factory, const GPUShaderObject& shader)
{
    try
    {
        const auto* vertex = dynamic_cast<const ShaderVulkan*>(&shader);
        return vertex && DescribeVertex(factory, *vertex).stride != 0;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan vertex input: %s", e.what());
        return false;
    }
}

Pipeline& RenderDeviceVulkan::PreparePipeline(const CVertexFactory& factory, const ShaderVulkan& vertex)
{
    auto attributes = DescribeVertex(factory, vertex);
    const auto found = std::find_if(pipelines_.begin(), pipelines_.end(), [&](const auto& entry) {
        return vertex.serial == entry->vertex && pixel_->serial == entry->pixel &&
            raster_ == entry->raster && attributes == entry->input;
    });
    if (found != pipelines_.end())
        return **found;
    auto result = std::make_unique<Pipeline>(device_);
    result->vertex = vertex.serial;
    result->pixel = pixel_->serial;
    result->raster = raster_;
    result->input = std::move(attributes);

    std::vector<VkDescriptorSetLayoutBinding> bindings;
    VkPipelineShaderStageCreateInfo stages[2]{};
    const std::array<const ShaderVulkan*, 2> shaders{&vertex, pixel_};
    for (size_t i = 0; i < shaders.size(); ++i)
    {
        const auto& shader = *shaders[i];
        auto& stage = stages[i];
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stage.module = shader.module;
        stage.pName = shader.reflection.entry.c_str();
        for (const auto& binding : shader.reflection.bindings)
            bindings.push_back({binding.binding, binding.type, 1, static_cast<VkShaderStageFlags>(stage.stage), nullptr});
    }
    VkDescriptorSetLayoutCreateInfo descriptor{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    descriptor.bindingCount = static_cast<uint32>(bindings.size());
    descriptor.pBindings = bindings.data();
    Check(vkCreateDescriptorSetLayout(device_, &descriptor, nullptr, &result->set), "vkCreateDescriptorSetLayout");
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &result->set;
    Check(vkCreatePipelineLayout(device_, &layout, nullptr, &result->layout), "vkCreatePipelineLayout");

    const VkVertexInputBindingDescription stream{0, result->input.stride, VK_VERTEX_INPUT_RATE_VERTEX};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &stream;
    input.vertexAttributeDescriptionCount = static_cast<uint32>(result->input.fields.size());
    input.pVertexAttributeDescriptions = result->input.fields.data();
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    constexpr VkCullModeFlags cull[]{VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT, VK_CULL_MODE_NONE};
    raster.cullMode = cull[static_cast<size_t>(raster_.cullMode)];
    raster.frontFace = raster_.frontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState target{};
    target.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
        VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    color.attachmentCount = 1;
    color.pAttachments = &target;
    constexpr VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<uint32>(std::size(states));
    dynamic.pDynamicStates = states;

    VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipeline.stageCount = 2;
    pipeline.pStages = stages;
    pipeline.pVertexInputState = &input;
    pipeline.pInputAssemblyState = &assembly;
    pipeline.pViewportState = &viewport;
    pipeline.pRasterizationState = &raster;
    pipeline.pMultisampleState = &samples;
    pipeline.pDepthStencilState = &depth;
    pipeline.pColorBlendState = &color;
    pipeline.pDynamicState = &dynamic;
    pipeline.layout = result->layout;
    pipeline.renderPass = pass_;
    Check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &result->handle),
        "vkCreateGraphicsPipelines");
    pipelines_.push_back(std::move(result));
    return *pipelines_.back();
}

VkDescriptorSet RenderDeviceVulkan::AllocateDrawSet(VkDescriptorSetLayout layout)
{
    VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    info.descriptorSetCount = 1;
    info.pSetLayouts = &layout;
    for (;;)
    {
        const bool newPool = poolIndex_ == drawPools_.size();
        if (newPool)
        {
            constexpr VkDescriptorPoolSize sizes[]{
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1024}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 512},
                {VK_DESCRIPTOR_TYPE_SAMPLER, 512},
            };
            VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pool.maxSets = 256;
            pool.poolSizeCount = static_cast<uint32>(std::size(sizes));
            pool.pPoolSizes = sizes;
            VkDescriptorPool handle = VK_NULL_HANDLE;
            Check(vkCreateDescriptorPool(device_, &pool, nullptr, &handle), "create Vulkan draw descriptor pool");
            drawPools_.push_back(handle);
        }
        info.descriptorPool = drawPools_[poolIndex_];
        VkDescriptorSet result = VK_NULL_HANDLE;
        const auto status = vkAllocateDescriptorSets(device_, &info, &result);
        if (!newPool && (status == VK_ERROR_OUT_OF_POOL_MEMORY || status == VK_ERROR_FRAGMENTED_POOL))
        {
            ++poolIndex_;
            continue;
        }
        Check(status, "vkAllocateDescriptorSets");
        return result;
    }
}

VkDescriptorBufferInfo RenderDeviceVulkan::Snapshot(const BufferVulkan& source)
{
    const VkDeviceSize size = source.uniformBytes.size();
    const auto aligned = [&](const UniformPage& page) {
        return (page.used + uniformAlignment_ - 1) / uniformAlignment_ * uniformAlignment_;
    };
    auto page = std::find_if(uniformPages_.begin(), uniformPages_.end(), [&](const UniformPage& item) {
        return aligned(item) + size <= item.size;
    });
    if (page == uniformPages_.end())
    {
        const auto capacity = (std::max)(VkDeviceSize{256 * 1024}, size);
        uniformPages_.push_back({AllocateBuffer(capacity, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostMemory), capacity});
        page = std::prev(uniformPages_.end());
    }
    const auto offset = aligned(*page);
    std::memcpy(static_cast<uint8*>(page->buffer->mapped) + offset, source.uniformBytes.data(), static_cast<size_t>(size));
    page->used = offset + size;
    return {page->buffer->buffer, offset, size};
}

VkSampler RenderDeviceVulkan::GetSampler(const SamplerDesc& desc)
{
    const auto found = std::find_if(samplers_.begin(), samplers_.end(), [&](const auto& item) { return item.first == desc; });
    if (found != samplers_.end()) return found->second;
    const auto address = [](TextureAddress mode) {
        return mode == TextureAddress::Clamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    };
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.minFilter = info.magFilter = desc.filter == TextureFilter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.addressModeU = address(desc.addressU);
    info.addressModeV = address(desc.addressV);
    info.addressModeW = address(desc.addressW);
    VkSampler sampler = VK_NULL_HANDLE;
    Check(vkCreateSampler(device_, &info, nullptr, &sampler), "vkCreateSampler");
    samplers_.emplace_back(desc, sampler);
    return sampler;
}

void RenderDeviceVulkan::BindDrawDescriptors(const Pipeline& pipeline)
{
    const auto set = AllocateDrawSet(pipeline.set);
    const auto count = vertex_->reflection.bindings.size() + pixel_->reflection.bindings.size();
    std::vector<VkWriteDescriptorSet> writes;
    std::vector<VkDescriptorBufferInfo> buffers;
    std::vector<VkDescriptorImageInfo> images;
    writes.reserve(count);
    buffers.reserve(count);
    images.reserve(count);
    const std::array<const ShaderVulkan*, 2> shaders{vertex_, pixel_};
    for (size_t i = 0; i < shaders.size(); ++i)
    {
        const auto& bound = bindings_[i];
        for (const auto& resource : shaders[i]->reflection.bindings)
        {
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = set;
            write.dstBinding = resource.binding;
            write.descriptorType = resource.type;
            write.descriptorCount = 1;
            if (resource.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            {
                const auto constant = bound.uniforms.find(resource.slot);
                if (constant == bound.uniforms.end() || !constant->second || constant->second->uniformBytes.empty())
                    throw std::runtime_error("missing Vulkan constant buffer");
                buffers.push_back(Snapshot(*constant->second));
                write.pBufferInfo = &buffers.back();
            }
            else if (resource.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
            {
                const auto found = bound.textures.find(resource.slot);
                const auto* texture = found != bound.textures.end() && found->second ?
                    found->second : static_cast<const TextureVulkan*>(fallbackTexture_.get());
                images.push_back({VK_NULL_HANDLE, texture->storage->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
                write.pImageInfo = &images.back();
            }
            else
            {
                const auto found = bound.samplers.find(resource.slot);
                images.push_back({GetSampler(found == bound.samplers.end() ? SamplerDesc{} : found->second),
                    VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED});
                write.pImageInfo = &images.back();
            }
            writes.push_back(write);
        }
    }
    vkUpdateDescriptorSets(device_, static_cast<uint32>(writes.size()), writes.data(), 0, nullptr);
    vkCmdBindDescriptorSets(frame_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.layout, 0, 1, &set, 0, nullptr);
}

bool RenderDeviceVulkan::ExecuteShaderDraw(const RenderOperator& op, const GPUShaderObject& shader)
{
    if (!insidePass_ || !vertex_ || vertex_ != &shader || !pixel_ || !op.mVertexFactory ||
        op.PrimType != RenderOperator::PT_TRIANGLELIST || op.IndexCount <= 0 ||
        !viewport_.extent.width || !viewport_.extent.height)
        return false;
    const auto* geometry = dynamic_cast<const GeometryVulkan*>(op.GeometryBuffer);
    if (!geometry || op.StartIndex > geometry->indexCount ||
        static_cast<uint32>(op.IndexCount) > geometry->indexCount - op.StartIndex)
        return false;
    try
    {
        const auto& pipeline = PreparePipeline(*op.mVertexFactory, *vertex_);
        vkCmdBindPipeline(frame_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.handle);
        BindDrawDescriptors(pipeline);
        // A negative height preserves D3D's framebuffer orientation.
        const VkViewport viewport{static_cast<float>(viewport_.offset.x),
            static_cast<float>(viewport_.offset.y) + viewport_.extent.height,
            static_cast<float>(viewport_.extent.width), -static_cast<float>(viewport_.extent.height), 0.0f, 1.0f};
        vkCmdSetViewport(frame_, 0, 1, &viewport);
        vkCmdSetScissor(frame_, 0, 1, &viewport_);
        const auto vertex = static_cast<const BufferVulkan&>(*geometry->vertices).storage->buffer;
        const auto index = static_cast<const BufferVulkan&>(*geometry->indices).storage->buffer;
        const VkDeviceSize start = 0;
        vkCmdBindVertexBuffers(frame_, 0, 1, &vertex, &start);
        vkCmdBindIndexBuffer(frame_, index, 0, geometry->indexType);
        vkCmdDrawIndexed(frame_, op.IndexCount, 1, op.StartIndex, op.BaseVertexIndex, 0);
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan draw: %s", e.what());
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
    if (failed_ || !insidePass_)
        return false;
    try
    {
        vkCmdEndRenderPass(frame_);
        insidePass_ = false;
        if (!swapchain_) CreateSwapchain();
        if (!swapchain_)
        {
            Submit();
            return true;
        }
        uint32 index = 0;
        constexpr uint64 acquireTimeoutNs = 16000000;
        const auto acquire = vkAcquireNextImageKHR(device_, swapchain_, acquireTimeoutNs,
            imageAvailable_, VK_NULL_HANDLE, &index);
        if (acquire == VK_TIMEOUT || acquire == VK_NOT_READY)
        {
            Submit();
            return true;
        }
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR)
        {
            Submit();
            Check(vkDeviceWaitIdle(device_), "wait before Vulkan swapchain replacement");
            DestroySwapchain();
            return true;
        }
        if (acquire != VK_SUBOPTIMAL_KHR) Check(acquire, "vkAcquireNextImageKHR");
        const auto image = swapImages_[index];
        ImageBarrier(frame_, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32>(extent_.width), static_cast<int32>(extent_.height), 1};
        blit.dstOffsets[1] = {static_cast<int32>(swapExtent_.width), static_cast<int32>(swapExtent_.height), 1};
        vkCmdBlitImage(frame_, color_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        ImageBarrier(frame_, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
        Submit(imageAvailable_, renderFinished_[index]);
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &renderFinished_[index];
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain_;
        present.pImageIndices = &index;
        const auto status = vkQueuePresentKHR(queue_, &present);
        if (status == VK_ERROR_OUT_OF_DATE_KHR || status == VK_SUBOPTIMAL_KHR || acquire == VK_SUBOPTIMAL_KHR)
        {
            Check(vkDeviceWaitIdle(device_), "wait before Vulkan swapchain replacement");
            DestroySwapchain();
        }
        else
            Check(status, "vkQueuePresentKHR");
        return true;
    }
    catch (const std::exception& e)
    {
        failed_ = true;
        GLog->Error("Vulkan present: %s", e.what());
        return false;
    }
}

bool RenderDeviceVulkan::Capture(FramePixels& frame)
{
    if (failed_ || !insidePass_)
        return false;
    try
    {
        const auto size = static_cast<VkDeviceSize>(extent_.width) * extent_.height * 4;
        auto readback = AllocateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, HostMemory);
        vkCmdEndRenderPass(frame_);
        insidePass_ = false;
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {extent_.width, extent_.height, 1};
        vkCmdCopyImageToBuffer(frame_, color_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback->buffer, 1, &copy);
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

bool RenderDeviceVulkan::EnableGui(HWND window)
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
        if (!ImGui_ImplWin32_Init(window))
            throw std::runtime_error("ImGui Win32 initialization failed");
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
    if (!ImGui_ImplVulkan_Init(&info, pass_))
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
    ImGui_ImplWin32_NewFrame();
    io.DisplaySize = ImVec2(static_cast<float>(extent_.width), static_cast<float>(extent_.height));
    io.DisplayFramebufferScale = ImVec2(1, 1);
    ImGui::NewFrame();
}

void RenderDeviceVulkan::GuiDraw()
{
    if (!gui_) return;
    ImGui::Render();
    if (insidePass_)
    {
        try
        {
            ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), frame_);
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
        if (io.BackendPlatformName) ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(gui_);
        if (previous != gui_)
            ImGui::SetCurrentContext(previous);
        gui_ = nullptr;
    }
    if (guiPool_) vkDestroyDescriptorPool(device_, guiPool_, nullptr);
    guiPool_ = VK_NULL_HANDLE;
}

RenderDeviceVulkan& VulkanDevice()
{
    return static_cast<RenderDeviceVulkan&>(*GRenderDevice);
}

} // namespace

IRenderDevice* CreateVulkanDevice(CScreen* screen)
{
    try
    {
        auto device = std::make_unique<RenderDeviceVulkan>();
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

bool ReadVulkanFrame(FramePixels& frame) { return VulkanDevice().Capture(frame); }
bool EnableVulkanGui(CScreen* screen) { return VulkanDevice().EnableGui(GetHWNDFromScreen(screen)); }
void VulkanGuiNewFrame() { VulkanDevice().GuiStartFrame(); }
void VulkanGuiRender() { VulkanDevice().GuiDraw(); }
void VulkanGuiCleanup() { VulkanDevice().GuiEnd(); }

} // namespace Aurora
