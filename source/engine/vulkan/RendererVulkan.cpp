#include "vulkan/VulkanRenderer.h"
#include "vulkan/VulkanShaderReflection.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/Renderer.h"
#include "Resource/FileSystem.h"
#include "stb/stb_image.h"
#include "imgui.h"
#include "imgui_impl_vulkan.h"
#if defined(_WIN32)
#include "PlatformWin.h"
#include "imgui_impl_win32.h"
#elif defined(__ANDROID__)
#include "AndroidHost.h"
#elif defined(GA_PLATFORM_OHOS)
#include "HarmonyHost.h"
#endif
#if defined(GA_PLATFORM_ANDROID) || defined(GA_PLATFORM_OHOS)
#include "GuiTouch.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace Aurora
{
namespace
{

constexpr auto ColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto DepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr auto HostMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr VkPipelineStageFlags PresentTransferStage = VK_PIPELINE_STAGE_TRANSFER_BIT;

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

VkFormat MapVulkanFormat(Surface::Format format)
{
    switch (format)
    {
    case Surface::FMT_A32B32G32R32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case Surface::FMT_A16B16G16R16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case Surface::FMT_A16B16G16R16: return VK_FORMAT_R16G16B16A16_UNORM;
    case Surface::FMT_R8G8B8A8: return VK_FORMAT_R8G8B8A8_UNORM;
    case Surface::FMT_R32F: return VK_FORMAT_R32_SFLOAT;
    case Surface::FMT_R32_TYPELESS: return VK_FORMAT_D32_SFLOAT;
    case Surface::FMT_R16F: return VK_FORMAT_R16_SFLOAT;
    case Surface::FMT_D24S8: return VK_FORMAT_D24_UNORM_S8_UINT;
    case Surface::FMT_D16: return VK_FORMAT_D16_UNORM;
    case Surface::FMT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    case Surface::FMT_D32F: return VK_FORMAT_D32_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

uint32 BytesPerPixelVulkan(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R16G16B16A16_UNORM: return 8;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D24_UNORM_S8_UINT: return 4;
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_D16_UNORM: return 2;
    default: return 0;
    }
}

uint16 FloatToHalf(float value)
{
    uint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32 sign = (bits >> 16) & 0x8000u;
    const uint32 exponent = (bits >> 23) & 0xffu;
    uint32 mantissa = bits & 0x7fffffu;
    if (exponent == 0xffu)
        return static_cast<uint16>(sign | 0x7c00u | (mantissa ? 0x0200u : 0u));
    const int unbiased = static_cast<int>(exponent) - 127 + 15;
    if (unbiased >= 31)
        return static_cast<uint16>(sign | 0x7c00u);
    if (unbiased <= 0)
    {
        if (unbiased < -10)
            return static_cast<uint16>(sign);
        mantissa = (mantissa | 0x800000u) >> (1 - unbiased);
        return static_cast<uint16>(sign | ((mantissa + 0x1000u) >> 13));
    }
    return static_cast<uint16>(sign | (static_cast<uint32>(unbiased) << 10) | ((mantissa + 0x1000u) >> 13));
}

void Check(VkResult result, const char* operation)
{
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(operation) + " failed (" + std::to_string(result) + ")");
}

struct VulkanDeviceLifetime
{
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;

    ~VulkanDeviceLifetime()
    {
        if (device)
            vkDestroyDevice(device, nullptr);
        if (messenger && instance)
        {
            auto destroyMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroyMessenger)
                destroyMessenger(instance, messenger, nullptr);
        }
        if (instance)
            vkDestroyInstance(instance, nullptr);
    }
};

struct BufferStorage
{
    explicit BufferStorage(std::shared_ptr<VulkanDeviceLifetime> ctx)
        : lifetime(std::move(ctx)), device(lifetime->device) {}
    ~BufferStorage()
    {
        if (mapped) vkUnmapMemory(device, memory);
        if (buffer) vkDestroyBuffer(device, buffer, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
    }
    std::shared_ptr<VulkanDeviceLifetime> lifetime;
    VkDevice device;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
};

struct ImageStorage
{
    explicit ImageStorage(std::shared_ptr<VulkanDeviceLifetime> ctx)
        : lifetime(std::move(ctx)), device(lifetime->device) {}
    ~ImageStorage()
    {
        if (view) vkDestroyImageView(device, view, nullptr);
        if (image) vkDestroyImage(device, image, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
    }
    std::shared_ptr<VulkanDeviceLifetime> lifetime;
    VkDevice device;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageUsageFlags usage = 0;
    uint32 mipLevels = 1;
    uint32 arrayLayers = 1;
};

struct RenderTargetVulkan final : RenderTarget
{
    RenderTargetVulkan(const Desc& desc, std::shared_ptr<ImageStorage> image)
        : RenderTarget(desc), storage(std::move(image)) {}
    std::shared_ptr<ImageStorage> storage;
};

struct Framebuffer
{
    explicit Framebuffer(VkDevice device) : device(device) {}
    ~Framebuffer() { if (handle) vkDestroyFramebuffer(device, handle, nullptr); }
    VkDevice device;
    VkFramebuffer handle = VK_NULL_HANDLE;
    std::shared_ptr<ImageStorage> color, depth;
};

struct OutputState
{
    RenderTargetVulkan* color = nullptr;
    RenderTargetVulkan* depth = nullptr;
    VkRect2D viewport{};
    RasterizerDesc raster;
    DepthStencilDesc depthState;
    BlendDesc blendState;
    Color blendFactor = Color::BLACK;
    uint32 stencilRef = 0;
};

struct RenderStateVulkan final : RenderStateObject
{
    enum class Kind { Blend, Rasterizer };
    Kind kind = Kind::Blend;
    BlendDesc blend{};
    RasterizerDesc raster{};
};

struct TextureVulkan final : Texture
{
    TextureVulkan(const Desc& desc, Type type, std::unique_ptr<ImageStorage> image)
        : Texture(desc), storage(std::move(image))
    {
        type_ = type;
    }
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
    uint32 vertexCount = 0;
    uint32 indexCount = 0;
    VkIndexType indexType = VK_INDEX_TYPE_UINT32;
};

struct ShaderVulkan final : GPUShaderObject
{
    explicit ShaderVulkan(std::shared_ptr<VulkanDeviceLifetime> ctx)
        : lifetime(std::move(ctx)), device(lifetime->device) {}
    ~ShaderVulkan() override { if (module) vkDestroyShaderModule(device, module, nullptr); }
    std::shared_ptr<VulkanDeviceLifetime> lifetime;
    VkDevice device;
    VkShaderModule module = VK_NULL_HANDLE;
    ShaderStage stage = ShaderStage::Vertex;
    VulkanShaderReflection reflection;
    uint64 serial = 0;
};

struct VertexInput
{
    uint32 stride = 0;
    bool perInstance = false;
    std::vector<VkVertexInputAttributeDescription> fields;
    bool operator==(const VertexInput& rhs) const
    {
        return stride == rhs.stride && perInstance == rhs.perInstance && fields.size() == rhs.fields.size() &&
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
    VertexInput result{factory.GetStride(), false, {}};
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
    DepthStencilDesc depthState;
    BlendDesc blendState;
    RenderOperator::EPrimitiveType topology = RenderOperator::PT_TRIANGLELIST;
    VkFormat colorFormat = VK_FORMAT_UNDEFINED;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    uint64 vertex = 0, pixel = 0;
};

struct Bindings
{
    std::map<uint32, const BufferVulkan*> uniforms;
    std::map<uint32, const Texture*> textures;
    std::map<uint32, SamplerDesc> samplers;
};

VkImageAspectFlags BarrierAspect(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D16_UNORM:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

void ImageBarrier(VkCommandBuffer command, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
    VkPipelineStageFlags source, VkPipelineStageFlags destination, VkAccessFlags before, VkAccessFlags after,
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT, uint32 mipLevels = 1, uint32 arrayLayers = 1)
{
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = before;
    barrier.dstAccessMask = after;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, 0, mipLevels, 0, arrayLayers};
    vkCmdPipelineBarrier(command, source, destination, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

struct ImageAccess
{
    VkPipelineStageFlags stages;
    VkAccessFlags access;
};

ImageAccess TargetAccess(VkImageLayout layout)
{
    switch (layout)
    {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return {VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
    case VK_IMAGE_LAYOUT_GENERAL:
        return {VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT};
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        return {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_READ_BIT};
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT};
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
    default:
        return {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0};
    }
}

void TransitionTarget(VkCommandBuffer command, ImageStorage& image, VkImageLayout layout)
{
    if (image.layout == layout && layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        return;
    const auto before = TargetAccess(image.layout);
    const auto after = TargetAccess(layout);
    ImageBarrier(command, image.image, image.layout, layout, before.stages, after.stages, before.access, after.access,
        BarrierAspect(image.format), image.mipLevels, image.arrayLayers);
    image.layout = layout;
}

uint64 PackDepthState(const DepthStencilDesc& d)
{
    return (d.depthEnable ? 1ull : 0ull) | (d.depthWrite ? 2ull : 0ull) |
        (static_cast<uint64>(d.depthFunc) << 2) | (d.stencilEnable ? 64ull : 0ull);
}

uint64 PackRasterState(const RasterizerDesc& r)
{
    return (r.frontCounterClockwise ? 1ull : 0ull) | (static_cast<uint64>(r.cullMode) << 1) |
        (static_cast<uint64>(r.fillMode) << 3) | (r.antialiasedLine ? 16ull : 0ull) |
        ((static_cast<uint64>(static_cast<uint32>(r.depthBias)) & 0xffffffull) << 8) |
        ((static_cast<uint64>(static_cast<uint32>(r.slopeScaledDepthBias)) & 0xffffffffull) << 32);
}

uint64 PackBlendState(const BlendDesc& b, const Color& f)
{
    uint64 packed = (b.blendEnable ? 1ull : 0ull) | (static_cast<uint64>(b.srcBlend) << 1) |
        (static_cast<uint64>(b.destBlend) << 5) | (static_cast<uint64>(b.blendOp) << 9) |
        (static_cast<uint64>(b.writeMask) << 12) | (b.alphaToCoverage ? (1ull << 20) : 0ull);
    uint32 rgba[4]{};
    std::memcpy(rgba, f.Ptr(), sizeof(rgba));
    for (uint32 v : rgba)
        packed ^= (static_cast<uint64>(v) * 0x9e3779b97f4a7c15ull) ^ (packed << 7);
    return packed;
}

class RenderDeviceVulkan final : public IRenderDevice
{
public:
    ~RenderDeviceVulkan() override;
    void Initialize(CScreen& screen);
    void PrepareForShutdown() noexcept override;
    void Shutdown() override { delete this; }
    uint64 GetDeviceGeneration() const override { return generation_; }
    bool SupportsCompute() const override { return supportsCompute_; }
    bool Present() override;
    PresentationStats GetPresentationStats() const override { return presentation_; }
    bool ResizeFrameBuffer(uint width, uint height) override;
    void Clear(int, const Color&, float, uint8) override;
    void GetFrameBufferSize(uint& width, uint& height) override { width = extent_.width; height = extent_.height; }
    void SetViewport(int x, int y, uint width, uint height) override { output_.viewport = {{x, y}, {width, height}}; }
    bool SetRasterizerState(const RasterizerDesc& state) override
    {
        if (state.fillMode == FillMode::WireFrame && !supportsFillModeNonSolid_)
            return false;
        output_.raster = state;
        Profiler::Get().RecordPipelineStateChange();
        return true;
    }
    bool SetDepthStencilState(const DepthStencilDesc& state, uint32 stencilRef = 0) override
    {
        output_.depthState = state;
        output_.stencilRef = stencilRef;
        Profiler::Get().RecordPipelineStateChange();
        return true;
    }
    bool SetBlendState(const BlendDesc& state, const Color& blendFactor = Color::BLACK) override
    {
        output_.blendState = state;
        output_.blendFactor = blendFactor;
        Profiler::Get().RecordPipelineStateChange();
        return true;
    }
    bool BeginRenderPass(const RenderPassDesc&) override;
    void EndRenderPass() override;
    RenderOutputStateSnapshot CaptureOutputState() const override;
    std::unique_ptr<Texture> CreateTexture2D(const Texture::Desc&, const Texture::InitialData&) override;
    std::unique_ptr<Texture> CreateTextureCube(const Texture::Desc&, const Texture::InitialData*, size_t) override;
    bool ReadTexture2D(const Texture&, void*, size_t) override;
    std::unique_ptr<GPUBuffer> CreateBuffer(const GPUBufferDesc&, const void*) override;
    bool UpdateBuffer(GPUBuffer&, const void*, size_t) override;
    bool ReadBuffer(const GPUBuffer&, void*, size_t) override;
    std::unique_ptr<Texture> CreateComputeTexture(const Texture::Desc&) override;
    bool DispatchTextures(const TextureDispatch*, size_t, double*) override;
    bool DispatchCompute(const ComputeDispatchDesc&) override;
    void MarkFrameStage(uint32 stage) override;
    bool GetFrameStageTimes(std::array<double, 3>& times) override;
    bool FinishFrame() override;
    CGPUGeometryBuffer* CreateGeometryBuffer(const CGeometry*, CVertexFactory*) override;
    std::unique_ptr<CGPUGeometryBuffer> CreateGeometryBuffer(const CGeometry*, CVertexFactory*,
        const GeometryBufferDesc&) override;
    std::unique_ptr<GPUShaderObject> CreateShaderStage(ShaderStage, const std::string&, const void*, size_t) override;
    bool PrepareShaderLayout(const CVertexFactory&, const GPUShaderObject&) override;
    void BindVertexShader(GPUShaderObject* shader) override
    {
        vertex_ = dynamic_cast<ShaderVulkan*>(shader);
        if (vertex_)
            Profiler::Get().RecordShaderBind();
    }
    void BindPixelShader(GPUShaderObject* shader) override
    {
        pixel_ = dynamic_cast<ShaderVulkan*>(shader);
        if (pixel_)
            Profiler::Get().RecordShaderBind();
    }
    void BindConstantBuffer(ShaderStage stage, uint32 slot, const GPUBuffer* buffer) override
    {
        if (stage != ShaderStage::Compute)
            bindings_[static_cast<size_t>(stage)].uniforms[slot] = dynamic_cast<const BufferVulkan*>(buffer);
    }
    void BindShaderTexture(ShaderStage stage, uint32 slot, Texture* texture) override
    {
        if (stage != ShaderStage::Compute)
        {
            bindings_[static_cast<size_t>(stage)].textures[slot] = texture;
            if (texture)
                Profiler::Get().RecordTextureBind();
        }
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
    bool EnableGui(CScreen* screen);
    void GuiStartFrame();
    void GuiDraw();
    void GuiEnd();

    GPUShaderObject* CreateGPUShaderObject(const ShaderCode&, BaseShader*) override { return nullptr; }
    Texture* CreateTexture(File*) override;
    Texture* CreateTexture(Texture::Type, const Texture::Desc&) override { return nullptr; }
    RenderTarget* CreateRenderTarget(const RenderTarget::Desc&) override;
    std::unique_ptr<RenderTarget> CreateColorTarget(uint, uint, Surface::Format) override;
    std::unique_ptr<RenderTarget> CreateDepthTarget(uint, uint, Surface::Format) override;
    RenderTarget* GetFrameBuffer() override { return mainColor_.get(); }
    RenderTarget* GetDepthStencil() override { return mainDepth_.get(); }
    void SetRenderTarget(uint, RenderTarget*) override;
    void SetDepthStencil(RenderTarget*) override;
    void SetRenderTarget(uint, RenderTarget**, RenderTarget*) override;
    void ExecuteOperator(const RenderOperator&) override;
    RenderStateObject* CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend,
        BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable) override;
    void BindBlendState(RenderStateObject* handle, const Color& BlendFactor) override;
    RenderStateObject* CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode,
        FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable) override;
    void BindRasterizerState(RenderStateObject* handle) override;
    Handle CreateShaderTextureBinding(GPUShaderObject*, const ShaderTextureBinding&) override { return -1; }
    void BindTexture(Handle, Texture*) override {}

private:
    void SelectDevice();
    VkRenderPass GetRenderPass(VkFormat colorFormat, VkFormat depthFormat);
    void CreateTargets(uint32 width, uint32 height);
    void CreateSwapchain();
    void DestroySwapchain();
    uint32 MemoryType(uint32 bits, VkMemoryPropertyFlags flags) const;
    std::unique_ptr<BufferStorage> AllocateBuffer(VkDeviceSize, VkBufferUsageFlags, VkMemoryPropertyFlags);
    std::unique_ptr<ImageStorage> AllocateImage(VkExtent2D, VkFormat, VkImageUsageFlags, VkImageAspectFlags,
        uint32 mipLevels = 1, uint32 arrayLayers = 1, VkImageCreateFlags createFlags = 0,
        VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D);
    void BeginFrame();
    std::unique_ptr<RenderTargetVulkan> AllocateTarget(const RenderTarget::Desc&);
    std::unique_ptr<Framebuffer> CreateFramebuffer(RenderTargetVulkan* color, RenderTargetVulkan* depth);
    bool SetOutputTargets(RenderTarget* color, RenderTarget* depth);
    void BeginOutputPass();
    void EndOutputPass();
    void ClearOutput(int mask, const Color&, float);
    void Submit(VkSemaphore wait = VK_NULL_HANDLE, VkSemaphore signal = VK_NULL_HANDLE);
    Pipeline& PreparePipeline(const CVertexFactory&, const ShaderVulkan&, RenderOperator::EPrimitiveType, bool perInstance);
    Pipeline& PrepareComputePipeline(const ShaderVulkan&);
    void CreatePipelineLayout(Pipeline&, const std::vector<VkDescriptorSetLayoutBinding>&);
    VkDescriptorSet AllocateDrawSet(VkDescriptorSetLayout);
    VkDescriptorBufferInfo Snapshot(const BufferVulkan&);
    VkSampler GetSampler(const SamplerDesc&);
    void BindDrawDescriptors(const Pipeline&);
    void RebuildGuiRenderer();
    template<class Record> void Upload(Record&& record);

    std::shared_ptr<VulkanDeviceLifetime> lifetime_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_{};
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32 family_ = 0;
    bool supportsCompute_ = false;
    bool supportsFillModeNonSolid_ = false;
    bool swapchainSuboptimalOk_ = false;
    uint32 maxStorageRange_ = 0;
    std::array<uint32, 3> maxComputeGroups_{};
    VkExtent2D maxTargetExtent_{};
    VkDeviceSize uniformAlignment_ = 1, maxUniformRange_ = 0;
    VkCommandPool commands_ = VK_NULL_HANDLE;
    VkCommandBuffer frame_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    std::map<std::pair<VkFormat, VkFormat>, VkRenderPass> renderPasses_;
    std::unique_ptr<RenderTargetVulkan> mainColor_, mainDepth_;
    std::unique_ptr<Framebuffer> mainFramebuffer_;
    std::vector<std::unique_ptr<Framebuffer>> framebuffers_;
    std::vector<std::shared_ptr<ImageStorage>> sampledTargets_;
    VkExtent2D extent_{}, swapExtent_{};
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkSemaphore imageAvailable_ = VK_NULL_HANDLE;
    std::vector<VkImage> swapImages_;
    std::vector<VkSemaphore> renderFinished_;
    Framebuffer* activeFramebuffer_ = nullptr;
    bool recording_ = false;
    bool failed_ = false;
    bool extendedStorage_ = false;
    uint32 timestampBits_ = 0;
    PresentationStats presentation_;
    double timestampPeriod_ = 0;
    VkQueryPool frameStamps_ = VK_NULL_HANDLE;
    uint32 frameTimingStage_ = 0;
    bool frameTimingReady_ = false;
    uint64 generation_ = 0, shaderSerial_ = 0;
    OutputState output_;
    std::vector<OutputState> outputStack_;
    ShaderVulkan* vertex_ = nullptr;
    ShaderVulkan* pixel_ = nullptr;
    std::array<Bindings, 2> bindings_;
    std::vector<std::unique_ptr<Pipeline>> pipelines_;
    std::map<uint64, std::unique_ptr<Pipeline>> computePipelines_;
    VkDescriptorPool computePool_ = VK_NULL_HANDLE;
    std::vector<std::unique_ptr<BufferStorage>> computeUniforms_;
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
    std::unique_ptr<Texture> fallbackCubeTexture_;
    VkDescriptorPool guiPool_ = VK_NULL_HANDLE;
    ImGuiContext* gui_ = nullptr;
    bool guiRendererReady_ = false;
};


void RenderDeviceVulkan::Initialize(CScreen& screen)
{
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "GaEngine";
    app.apiVersion = VK_API_VERSION_1_1;
#if defined(_WIN32)
    std::vector<const char*> instanceExtensions{VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
#elif defined(__ANDROID__)
    std::vector<const char*> instanceExtensions{VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
#elif defined(GA_PLATFORM_OHOS)
    std::vector<const char*> instanceExtensions{VK_KHR_SURFACE_EXTENSION_NAME, VK_OHOS_SURFACE_EXTENSION_NAME};
#endif
    std::vector<const char*> instanceLayers;
    bool enableDebugMessenger = false;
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
                    uint32 extCount = 0;
                    if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, nullptr) == VK_SUCCESS)
                    {
                        std::vector<VkExtensionProperties> exts(extCount);
                        if (vkEnumerateInstanceExtensionProperties(nullptr, &extCount, exts.data()) == VK_SUCCESS)
                        {
                            if (std::any_of(exts.begin(), exts.end(), [](const auto& e) {
                                return std::strcmp(e.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
                            }))
                            {
                                instanceExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
                                enableDebugMessenger = true;
                            }
                        }
                    }
                }
                else if (GLog)
                {
                    GLog->Warning("Vulkan validation layer VK_LAYER_KHRONOS_validation is unavailable. Continuing without it.");
                }
            }
        }
    }
    VkInstanceCreateInfo instance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance.pApplicationInfo = &app;
    instance.enabledLayerCount = static_cast<uint32>(instanceLayers.size());
    instance.ppEnabledLayerNames = instanceLayers.empty() ? nullptr : instanceLayers.data();
    instance.enabledExtensionCount = static_cast<uint32>(instanceExtensions.size());
    instance.ppEnabledExtensionNames = instanceExtensions.data();
    Check(vkCreateInstance(&instance, nullptr, &instance_), "vkCreateInstance (Vulkan 1.1)");
    lifetime_ = std::make_shared<VulkanDeviceLifetime>();
    lifetime_->instance = instance_;
    if (enableDebugMessenger)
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
    const char* extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkPhysicalDeviceFeatures available{};
    vkGetPhysicalDeviceFeatures(physical_, &available);
    extendedStorage_ = available.shaderStorageImageExtendedFormats != VK_FALSE;
    VkPhysicalDeviceFeatures enabledFeatures{};
    enabledFeatures.shaderStorageImageExtendedFormats = available.shaderStorageImageExtendedFormats;
    enabledFeatures.fillModeNonSolid = supportsFillModeNonSolid_ ? VK_TRUE : VK_FALSE;
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device.queueCreateInfoCount = 1;
    device.pQueueCreateInfos = &queue;
    device.enabledExtensionCount = 1;
    device.ppEnabledExtensionNames = &extension;
    device.pEnabledFeatures = &enabledFeatures;
    Check(vkCreateDevice(physical_, &device, nullptr, &device_), "vkCreateDevice");
    lifetime_->device = device_;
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
        pipelines_.clear();
        computePipelines_.clear();
        computeUniforms_.clear();
        if (computePool_) vkDestroyDescriptorPool(device_, computePool_, nullptr);
        for (const auto pool : drawPools_) vkDestroyDescriptorPool(device_, pool, nullptr);
        for (const auto& sampler : samplers_) vkDestroySampler(device_, sampler.second, nullptr);
        fallbackTexture_.reset();
        fallbackCubeTexture_.reset();
        uniformPages_.clear();
        mainFramebuffer_.reset();
        mainColor_.reset();
        mainDepth_.reset();
        for (const auto& entry : renderPasses_) vkDestroyRenderPass(device_, entry.second, nullptr);
        renderPasses_.clear();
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
    return result;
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
        Check(vkDeviceWaitIdle(device_), "wait for Vulkan resize");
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
        BeginOutputPass();
        const int mask = (desc.clearColor ? CLEAR_FRAME_BUFFER : 0) | (desc.clearDepth ? CLEAR_DEPTH_BUFFER : 0);
        ClearOutput(mask, desc.clearColorValue, desc.clearDepthValue);
        Profiler::Get().RecordRenderPass();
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

void RenderDeviceVulkan::BeginFrame()
{
    if (recording_)
        return;
    Check(vkResetCommandBuffer(frame_, 0), "vkResetCommandBuffer");
    framebuffers_.clear();
    sampledTargets_.clear();
    for (const auto pool : drawPools_) Check(vkResetDescriptorPool(device_, pool, 0), "reset Vulkan descriptor pool");
    poolIndex_ = 0;
    for (auto& page : uniformPages_) page.used = 0;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Check(vkBeginCommandBuffer(frame_, &begin), "vkBeginCommandBuffer");
    recording_ = true;
}

void RenderDeviceVulkan::BeginOutputPass()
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
    vkCmdBeginRenderPass(frame_, &pass, VK_SUBPASS_CONTENTS_INLINE);
    activeFramebuffer_ = framebuffer;
}

void RenderDeviceVulkan::EndOutputPass()
{
    if (!activeFramebuffer_)
        return;
    vkCmdEndRenderPass(frame_);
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

void RenderDeviceVulkan::Submit(VkSemaphore wait, VkSemaphore signal)
{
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
    Check(vkQueueSubmit(queue_, 1, &submit, fence_), "vkQueueSubmit");
    // Viewer resources can be replaced on the next update. The first backend has one frame in flight.
    Check(vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX), "wait for Vulkan frame");
    framebuffers_.clear();
    sampledTargets_.clear();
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
    if ((desc.nFormat != Surface::FMT_R8G8B8A8 && desc.nFormat != Surface::FMT_R8G8B8A8_SRGB &&
            desc.nFormat != Surface::FMT_R16F && desc.nFormat != Surface::FMT_A16B16G16R16F &&
            desc.nFormat != Surface::FMT_A16B16G16R16 && desc.nFormat != Surface::FMT_R32F &&
            desc.nFormat != Surface::FMT_A32B32G32R32F) ||
        desc.nMipLevels != 1 || desc.nDepth != 1 || desc.nUsage != Surface::USAGE_DEFAULT ||
        desc.bDynamic || desc.bMultiSample || !initial.pixels || !desc.nWidth || !desc.nHeight)
        return {};
    const auto row = static_cast<size_t>(desc.nWidth) * Surface::GetStride(desc.nFormat);
    if (initial.rowPitch < row || initial.size < row ||
        (initial.size - row) / initial.rowPitch < desc.nHeight - 1)
        return {};
    try
    {
        const VkExtent2D size{desc.nWidth, desc.nHeight};
        const auto format = MapVulkanFormat(desc.nFormat);
        if (format == VK_FORMAT_UNDEFINED)
            return {};
        auto image = AllocateImage(size, format,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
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
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        });
        image->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return std::make_unique<TextureVulkan>(desc, Texture::TP_2D, std::move(image));
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan texture upload: %s", e.what());
        return {};
    }
}

std::unique_ptr<Texture> RenderDeviceVulkan::CreateTextureCube(const Texture::Desc& desc,
    const Texture::InitialData* subresources, size_t subresourceCount)
{
    if (!subresources || !desc.nWidth || desc.nWidth != desc.nHeight || !desc.nMipLevels ||
        subresourceCount != static_cast<size_t>(6) * desc.nMipLevels)
        return {};
    VkFormat format = MapVulkanFormat(desc.nFormat);
    if (format == VK_FORMAT_UNDEFINED)
        return {};
    try
    {
        bool convertToHalf = false;
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(physical_, format, &props);
        if (format == VK_FORMAT_R32G32B32A32_SFLOAT &&
            !(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
        {
            format = VK_FORMAT_R16G16B16A16_SFLOAT;
            convertToHalf = true;
            GLog->Info("Vulkan cubemap: converting RGBA32F to RGBA16F for linear filtering.");
        }
        const uint32 dstPixelBytes = BytesPerPixelVulkan(format);
        const uint32 srcPixelBytes = Surface::GetStride(desc.nFormat);
        if (!dstPixelBytes || !srcPixelBytes)
            return {};

        VkDeviceSize totalStagingSize = 0;
        std::vector<VkDeviceSize> offsets(subresourceCount);
        for (uint32 face = 0; face < 6; ++face)
        {
            for (uint32 mip = 0; mip < desc.nMipLevels; ++mip)
            {
                const size_t idx = static_cast<size_t>(mip) + static_cast<size_t>(face) * desc.nMipLevels;
                const uint32 edge = (std::max)(1u, desc.nWidth >> mip);
                const size_t srcRow = static_cast<size_t>(edge) * srcPixelBytes;
                const auto& sub = subresources[idx];
                if (!sub.pixels || sub.rowPitch < srcRow || sub.size < srcRow ||
                    (sub.size - srcRow) / sub.rowPitch < edge - 1)
                    return {};
                totalStagingSize = (totalStagingSize + 15u) & ~VkDeviceSize{15u};
                offsets[idx] = totalStagingSize;
                totalStagingSize += static_cast<VkDeviceSize>(edge) * edge * dstPixelBytes;
            }
        }

        auto image = AllocateImage({desc.nWidth, desc.nHeight}, format,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, 6,
            VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, VK_IMAGE_VIEW_TYPE_CUBE);
        auto staging = AllocateBuffer(totalStagingSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, HostMemory);
        std::vector<VkBufferImageCopy> copies;
        copies.reserve(subresourceCount);
        for (uint32 face = 0; face < 6; ++face)
        {
            for (uint32 mip = 0; mip < desc.nMipLevels; ++mip)
            {
                const size_t idx = static_cast<size_t>(mip) + static_cast<size_t>(face) * desc.nMipLevels;
                const uint32 edge = (std::max)(1u, desc.nWidth >> mip);
                const auto& sub = subresources[idx];
                auto* dstBase = static_cast<uint8*>(staging->mapped) + offsets[idx];
                const auto* srcBase = static_cast<const uint8*>(sub.pixels);
                if (convertToHalf)
                {
                    for (uint32 y = 0; y < edge; ++y)
                    {
                        const auto* srcFloats = reinterpret_cast<const float*>(srcBase + static_cast<size_t>(y) * sub.rowPitch);
                        auto* dstHalves = reinterpret_cast<uint16*>(dstBase + static_cast<size_t>(y) * edge * 8);
                        for (uint32 i = 0; i < edge * 4; ++i)
                            dstHalves[i] = FloatToHalf(srcFloats[i]);
                    }
                }
                else
                {
                    const size_t dstRow = static_cast<size_t>(edge) * dstPixelBytes;
                    for (uint32 y = 0; y < edge; ++y)
                        std::memcpy(dstBase + static_cast<size_t>(y) * dstRow,
                            srcBase + static_cast<size_t>(y) * sub.rowPitch, dstRow);
                }
                VkBufferImageCopy copy{};
                copy.bufferOffset = offsets[idx];
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, face, 1};
                copy.imageExtent = {edge, edge, 1};
                copies.push_back(copy);
            }
        }

        Upload([&](VkCommandBuffer command) {
            ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, 6);
            vkCmdCopyBufferToImage(command, staging->buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                static_cast<uint32>(copies.size()), copies.data());
            ImageBarrier(command, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT, desc.nMipLevels, 6);
        });
        image->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        return std::make_unique<TextureVulkan>(desc, Texture::TP_CUBE, std::move(image));
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan cubemap upload: %s", e.what());
        return {};
    }
}

Texture* RenderDeviceVulkan::CreateTexture(File* file)
{
    if (!file)
        return nullptr;
    const auto size = file->Size();
    if (!size || size > static_cast<size_t>((std::numeric_limits<int>::max)()))
        return nullptr;
    vector<uint8> bytes(size);
    if (!file->Read(bytes.data(), static_cast<int>(size)))
        return nullptr;
    int width = 0, height = 0, channels = 0;
    const std::unique_ptr<uint8, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(bytes.data(), static_cast<int>(size), &width, &height, &channels, STBI_rgb_alpha),
        &stbi_image_free);
    if (!pixels || width <= 0 || height <= 0)
        return nullptr;
    Texture::Desc desc{};
    desc.nWidth = static_cast<uint>(width);
    desc.nHeight = static_cast<uint>(height);
    desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_R8G8B8A8;
    const uint rowPitch = desc.nWidth * 4;
    return CreateTexture2D(desc, {pixels.get(), static_cast<size_t>(rowPitch) * desc.nHeight, rowPitch}).release();
}

bool RenderDeviceVulkan::ReadTexture2D(const Texture& texture, void* destination, size_t byteSize)
{
    if (failed_ || !destination || !byteSize || !outputStack_.empty())
        return false;
    ImageStorage* image = nullptr;
    if (const auto* uploaded = dynamic_cast<const TextureVulkan*>(&texture))
        image = uploaded->storage.get();
    else if (const auto* target = dynamic_cast<const RenderTargetVulkan*>(&texture))
        image = target->storage.get();
    if (!image || image->device != device_ || !(image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        image->arrayLayers != 1)
        return false;
    const uint32 pixelBytes = BytesPerPixelVulkan(image->format);
    if (!pixelBytes)
        return false;
    const size_t totalBytes = static_cast<size_t>(image->extent.width) * image->extent.height * pixelBytes;
    if (byteSize < totalBytes)
        return false;
    try
    {
        auto staging = AllocateBuffer(totalBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, HostMemory);
        const auto recordCopy = [&](VkCommandBuffer command) {
            TransitionTarget(command, *image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {image->aspect, 0, 0, 1};
            copy.imageExtent = {image->extent.width, image->extent.height, 1};
            vkCmdCopyImageToBuffer(command, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                staging->buffer, 1, &copy);
            VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.buffer = staging->buffer;
            barrier.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                0, nullptr, 1, &barrier, 0, nullptr);
            if (image->usage & VK_IMAGE_USAGE_SAMPLED_BIT)
                TransitionTarget(command, *image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        };
        if (recording_)
        {
            EndOutputPass();
            recordCopy(frame_);
            Submit();
        }
        else
            Upload(recordCopy);
        std::memcpy(destination, staging->mapped, totalBytes);
        return true;
    }
    catch (const std::exception& e)
    {
        failed_ = true;
        GLog->Error("Vulkan ReadTexture2D: %s", e.what());
        return false;
    }
}

std::unique_ptr<GPUBuffer> RenderDeviceVulkan::CreateBuffer(const GPUBufferDesc& desc, const void* initial)
{
    if (!desc.byteSize || !desc.bindFlags)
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
            if (desc.bindFlags & GPU_BUFFER_BIND_CONSTANT)
                return {};
            VkBufferUsageFlags usage = 0;
            const bool needsSrv = (desc.bindFlags & GPU_BUFFER_BIND_SHADER_RESOURCE) != 0;
            const bool needsUav = (desc.bindFlags & GPU_BUFFER_BIND_UNORDERED_ACCESS) != 0;
            if (desc.bindFlags & GPU_BUFFER_BIND_VERTEX)
                usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            if (desc.bindFlags & GPU_BUFFER_BIND_INDEX)
                usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
            if (needsSrv || needsUav)
            {
                const bool raw = desc.viewType == GPUBufferViewType::Raw && desc.byteSize % 4 == 0;
                const bool structured = desc.viewType == GPUBufferViewType::Structured && desc.elementStride &&
                    desc.elementStride % 4 == 0 && desc.byteSize % desc.elementStride == 0 &&
                    !(desc.bindFlags & (GPU_BUFFER_BIND_VERTEX | GPU_BUFFER_BIND_INDEX));
                if ((!raw && !structured) || desc.byteSize > maxStorageRange_ ||
                    (desc.usage == GPUBufferUsage::Immutable && (!initial || needsUav)) ||
                    (needsUav && desc.usage != GPUBufferUsage::Default))
                    return {};
                usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            }
            if (desc.usage == GPUBufferUsage::Immutable && !initial)
                return {};
            if (!usage) return {};
            if (desc.deviceLocal && (initial || desc.usage != GPUBufferUsage::Default))
                return {};
            result->storage = AllocateBuffer(desc.byteSize,
                usage | (desc.deviceLocal ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : 0),
                desc.deviceLocal ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : HostMemory);
            if (initial) std::memcpy(result->storage->mapped, initial, desc.byteSize);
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
    if (!native || !bytes || !size || size != native->GetDesc().byteSize)
        return false;
    if (!native->uniformBytes.empty())
        std::memcpy(native->uniformBytes.data(), bytes, size);
    else if (native->storage && native->storage->mapped && native->storage->device == device_ &&
        (native->GetDesc().usage == GPUBufferUsage::Dynamic || native->GetDesc().usage == GPUBufferUsage::Default))
        std::memcpy(native->storage->mapped, bytes, size);
    else
        return false;
    Profiler::Get().RecordBufferUpdate(size);
    return true;
}

bool RenderDeviceVulkan::ReadBuffer(const GPUBuffer& buffer, void* destination, size_t size)
{
    const auto* native = dynamic_cast<const BufferVulkan*>(&buffer);
    if (failed_ || !native || !native->storage || native->storage->device != device_ ||
        !destination || !size || size > native->GetDesc().byteSize)
        return false;
    if (native->GetDesc().deviceLocal)
    {
        if (!FinishFrame())
            return false;
        try
        {
            auto staging = AllocateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, HostMemory);
            Upload([&](VkCommandBuffer command) {
                VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
                const VkBufferCopy copy{0, 0, size};
                vkCmdCopyBuffer(command, native->storage->buffer, staging->buffer, 1, &copy);
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                    0, 1, &barrier, 0, nullptr, 0, nullptr);
            });
            std::memcpy(destination, staging->mapped, size);
            return true;
        }
        catch (const std::exception& e)
        {
            GLog->Error("Vulkan buffer readback: %s", e.what());
            return false;
        }
    }
    std::memcpy(destination, native->storage->mapped, size);
    return true;
}

CGPUGeometryBuffer* RenderDeviceVulkan::CreateGeometryBuffer(const CGeometry* geometry, CVertexFactory* factory)
{
    return CreateGeometryBuffer(geometry, factory, GeometryBufferDesc{false, false}).release();
}

std::unique_ptr<CGPUGeometryBuffer> RenderDeviceVulkan::CreateGeometryBuffer(const CGeometry* geometry,
    CVertexFactory* factory, const GeometryBufferDesc& layout)
{
    if (!geometry || !factory)
        return {};
    vector<int8> vertices, indices;
    geometry->PrepareVertexData(vertices, factory->mVertexLayouts);
    geometry->PrepareIndexData(indices);
    const auto stride = geometry->GetIndexStride();
    if (vertices.empty() || vertices.size() > UINT32_MAX || indices.size() > UINT32_MAX ||
        (!indices.empty() && stride != 2 && stride != 4))
        return {};
    auto result = std::make_unique<GeometryVulkan>();
    GPUBufferDesc vertexDesc{};
    vertexDesc.byteSize = static_cast<uint32>(vertices.size());
    vertexDesc.elementStride = factory->GetStride();
    vertexDesc.usage = layout.writableVertices ? GPUBufferUsage::Default : GPUBufferUsage::Immutable;
    vertexDesc.bindFlags = GPU_BUFFER_BIND_VERTEX |
        (layout.writableVertices ? GPU_BUFFER_BIND_UNORDERED_ACCESS : GPU_BUFFER_BIND_NONE);
    vertexDesc.viewType = layout.writableVertices ? GPUBufferViewType::Raw : GPUBufferViewType::None;
    result->vertices = CreateBuffer(vertexDesc, vertices.data());
    if (!result->vertices)
        return {};
    result->vertexCount = static_cast<uint32>(vertices.size() / factory->GetStride());
    if (!indices.empty())
    {
        result->indices = CreateBuffer({static_cast<uint32>(indices.size()), stride,
            GPUBufferUsage::Immutable, GPU_BUFFER_BIND_INDEX}, indices.data());
        if (!result->indices)
            return {};
        result->indexCount = static_cast<uint32>(indices.size() / stride);
        result->indexType = stride == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    }
    return result;
}

std::unique_ptr<GPUShaderObject> RenderDeviceVulkan::CreateShaderStage(ShaderStage stage, const std::string& label,
    const void* bytes, size_t size)
{
    try
    {
        if (!bytes || !size || size % sizeof(uint32)) return {};
        auto shader = std::make_unique<ShaderVulkan>(lifetime_);
        shader->stage = stage;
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
        return vertex && vertex->stage == ShaderStage::Vertex && DescribeVertex(factory, *vertex).stride != 0;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan vertex input: %s", e.what());
        return false;
    }
}

void RenderDeviceVulkan::CreatePipelineLayout(Pipeline& pipeline,
    const std::vector<VkDescriptorSetLayoutBinding>& bindings)
{
    VkDescriptorSetLayoutCreateInfo descriptor{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    descriptor.bindingCount = static_cast<uint32>(bindings.size());
    descriptor.pBindings = bindings.data();
    Check(vkCreateDescriptorSetLayout(device_, &descriptor, nullptr, &pipeline.set), "vkCreateDescriptorSetLayout");
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &pipeline.set;
    Check(vkCreatePipelineLayout(device_, &layout, nullptr, &pipeline.layout), "vkCreatePipelineLayout");
}

Pipeline& RenderDeviceVulkan::PrepareComputePipeline(const ShaderVulkan& shader)
{
    if (auto it = computePipelines_.find(shader.serial); it != computePipelines_.end())
        return *it->second;
    auto result = std::make_unique<Pipeline>(device_);
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    for (const auto& binding : shader.reflection.bindings)
        bindings.push_back({binding.binding, binding.type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    CreatePipelineLayout(*result, bindings);
    VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = shader.module;
    pipeline.stage.pName = shader.reflection.entry.c_str();
    pipeline.layout = result->layout;
    Check(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &result->handle),
        "vkCreateComputePipelines");
    return *computePipelines_.emplace(shader.serial, std::move(result)).first->second;
}

std::unique_ptr<Texture> RenderDeviceVulkan::CreateComputeTexture(const Texture::Desc& desc)
{
    if (!supportsCompute_ || failed_ || !desc.nWidth || !desc.nHeight || desc.nDepth != 1 ||
        desc.nMipLevels != 1 || desc.bDynamic || desc.bMultiSample || desc.nUsage != Surface::USAGE_DEFAULT ||
        (desc.nFormat != Surface::FMT_R8G8B8A8 && desc.nFormat != Surface::FMT_A16B16G16R16F &&
            !(extendedStorage_ && desc.nFormat == Surface::FMT_R16F)))
        return {};
    const auto format = MapVulkanFormat(desc.nFormat);
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(physical_, format, &properties);
    constexpr auto required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if ((properties.optimalTilingFeatures & required) != required)
        return {};
    try
    {
        auto storage = AllocateImage({desc.nWidth, desc.nHeight}, format,
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);
        return std::make_unique<TextureVulkan>(desc, Texture::TP_2D, std::move(storage));
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan compute texture: %s", e.what());
        return {};
    }
}

bool RenderDeviceVulkan::DispatchTextures(const TextureDispatch* passes, size_t count, double* elapsed)
{
    if (!passes || !count || count > 4096 || !supportsCompute_ || failed_ || !outputStack_.empty())
        return false;
    struct BatchPool
    {
        VkDevice device;
        VkDescriptorPool handle = VK_NULL_HANDLE;
        VkQueryPool queries = VK_NULL_HANDLE;
        ~BatchPool()
        {
            if (queries) vkDestroyQueryPool(device, queries, nullptr);
            if (handle) vkDestroyDescriptorPool(device, handle, nullptr);
        }
    } pool{device_};
    struct Step
    {
        Pipeline* pipeline;
        ImageStorage* output;
        VkDescriptorSet set;
    };
    try
    {
        if (recording_)
        {
            EndOutputPass();
            Submit();
        }
        const auto n = static_cast<uint32>(count);
        const VkDescriptorPoolSize sizes[] = {
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 3 * n},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, n}, {VK_DESCRIPTOR_TYPE_SAMPLER, n}};
        VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        info.maxSets = n;
        info.poolSizeCount = static_cast<uint32>(std::size(sizes));
        info.pPoolSizes = sizes;
        Check(vkCreateDescriptorPool(device_, &info, nullptr, &pool.handle), "texture pass descriptors");

        std::vector<Step> steps(count);
        if (elapsed && timestampBits_)
        {
            VkQueryPoolCreateInfo query{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            query.queryType = VK_QUERY_TYPE_TIMESTAMP;
            query.queryCount = 2;
            Check(vkCreateQueryPool(device_, &query, nullptr, &pool.queries), "texture timestamps");
        }
        VkDeviceSize stride = 0;
        for (size_t i = 0; i < count; ++i)
        {
            const auto* cb = dynamic_cast<const BufferVulkan*>(passes[i].constants);
            if (!cb || cb->uniformBytes.empty() || cb->uniformBytes.size() > maxUniformRange_) return false;
            stride = (std::max)(stride, VkDeviceSize(cb->uniformBytes.size()));
        }
        stride = (stride + uniformAlignment_ - 1) & ~(uniformAlignment_ - 1);
        auto uniforms = AllocateBuffer(stride * count, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostMemory);
        // Prepare everything before changing tracked layouts. Each step needs a distinct
        // descriptor set and constant snapshot until the batch has completed.
        for (size_t i = 0; i < count; ++i)
        {
            auto& step = steps[i];
            const auto& pass = passes[i];
            const auto* shader = dynamic_cast<const ShaderVulkan*>(pass.shader);
            const auto* cb = dynamic_cast<const BufferVulkan*>(pass.constants);
            const auto* target = dynamic_cast<const TextureVulkan*>(pass.output);
            if (!shader || shader->device != device_ || shader->stage != ShaderStage::Compute ||
                !target || target->storage->device != device_ || !(target->storage->usage & VK_IMAGE_USAGE_STORAGE_BIT) ||
                !cb || cb->uniformBytes.empty() || cb->uniformBytes.size() > maxUniformRange_ ||
                !pass.groupsX || pass.groupsX > maxComputeGroups_[0] || !pass.groupsY || pass.groupsY > maxComputeGroups_[1])
                return false;
            step.output = target->storage.get();
            step.pipeline = &PrepareComputePipeline(*shader);
            VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            allocation.descriptorPool = pool.handle;
            allocation.descriptorSetCount = 1;
            allocation.pSetLayouts = &step.pipeline->set;
            Check(vkAllocateDescriptorSets(device_, &allocation, &step.set), "texture pass set");
            std::memcpy(static_cast<uint8*>(uniforms->mapped) + stride * i, cb->uniformBytes.data(), cb->uniformBytes.size());
            VkDescriptorBufferInfo buffer{uniforms->buffer, stride * i, cb->uniformBytes.size()};
            for (const auto& binding : shader->reflection.bindings)
            {
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = step.set;
                write.dstBinding = binding.binding;
                write.descriptorCount = 1;
                write.descriptorType = binding.type;
                VkDescriptorImageInfo image{};
                if (binding.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && binding.slot == 0)
                    write.pBufferInfo = &buffer;
                else if (binding.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && binding.slot == 0)
                    image = {VK_NULL_HANDLE, step.output->view, VK_IMAGE_LAYOUT_GENERAL};
                else if (binding.type == VK_DESCRIPTOR_TYPE_SAMPLER && binding.slot == 0)
                    image.sampler = GetSampler(pass.sampler);
                else if (binding.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && binding.slot < 3 && !binding.isCube)
                {
                    const auto* input = pass.inputs[binding.slot];
                    if (!input || input == target || input->GetType() != Texture::TP_2D)
                        return false;
                    const ImageStorage* source = nullptr;
                    if (auto* texture = dynamic_cast<const TextureVulkan*>(input))
                        source = texture->storage.get();
                    else if (auto* rt = dynamic_cast<const RenderTargetVulkan*>(input))
                        source = rt->storage.get();
                    if (!source || source->device != device_ || !(source->usage & VK_IMAGE_USAGE_SAMPLED_BIT))
                        return false;
                    if (source->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                        std::none_of(steps.begin(), steps.begin() + i, [&](const Step& s) { return s.output == source; }))
                        return false;
                    image = {VK_NULL_HANDLE, source->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                }
                else
                    return false;
                if (!write.pBufferInfo)
                    write.pImageInfo = &image;
                vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
            }
        }
        Upload([&](VkCommandBuffer command) {
            if (pool.queries)
            {
                vkCmdResetQueryPool(command, pool.queries, 0, 2);
                vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pool.queries, 0);
            }
            for (size_t i = 0; i < count; ++i)
            {
                const auto& step = steps[i];
                TransitionTarget(command, *step.output, VK_IMAGE_LAYOUT_GENERAL);
                vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, step.pipeline->handle);
                vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, step.pipeline->layout,
                    0, 1, &step.set, 0, nullptr);
                vkCmdDispatch(command, passes[i].groupsX, passes[i].groupsY, 1);
                TransitionTarget(command, *step.output, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            if (pool.queries)
                vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool.queries, 1);
        });
        uint64 stamps[2]{};
        if (pool.queries && vkGetQueryPoolResults(device_, pool.queries, 0, 2, sizeof(stamps), stamps,
                sizeof(uint64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
        {
            const auto mask = UINT64_MAX >> (64 - timestampBits_);
            *elapsed = double((stamps[1] - stamps[0]) & mask) * timestampPeriod_ / 1.0e6;
        }
        Profiler::Get().RecordComputeDispatch(static_cast<std::uint32_t>(count));
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan texture batch: %s", e.what());
        return false;
    }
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

bool RenderDeviceVulkan::FinishFrame()
{
    if (failed_ || !outputStack_.empty())
        return false;
    try
    {
        EndOutputPass();
        if (recording_)
            Submit();
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan frame completion: %s", e.what());
        return false;
    }
}

bool RenderDeviceVulkan::DispatchCompute(const ComputeDispatchDesc& desc)
{
    const auto* shader = dynamic_cast<const ShaderVulkan*>(desc.shader);
    if (!supportsCompute_ || failed_ || !outputStack_.empty() || !shader || shader->device != device_ ||
        shader->stage != ShaderStage::Compute || !desc.groupCountX || !desc.groupCountY || !desc.groupCountZ ||
        desc.groupCountX > maxComputeGroups_[0] || desc.groupCountY > maxComputeGroups_[1] ||
        desc.groupCountZ > maxComputeGroups_[2])
        return false;
    try
    {
        if (desc.recordInFrame)
        {
            BeginFrame();
            EndOutputPass();
        }
        else if (recording_)
        {
            EndOutputPass();
            Submit();
        }
        const auto& pipeline = PrepareComputePipeline(*shader);
        if (!desc.recordInFrame && !computePool_)
        {
            constexpr VkDescriptorPoolSize sizes[]{
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 160},
            };
            VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pool.maxSets = 1;
            pool.poolSizeCount = static_cast<uint32>(std::size(sizes));
            pool.pPoolSizes = sizes;
            Check(vkCreateDescriptorPool(device_, &pool, nullptr, &computePool_), "create Vulkan compute descriptor pool");
        }
        else if (!desc.recordInFrame)
            Check(vkResetDescriptorPool(device_, computePool_, 0), "reset Vulkan compute descriptor pool");

        VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocation.descriptorPool = computePool_;
        allocation.descriptorSetCount = 1;
        allocation.pSetLayouts = &pipeline.set;
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (desc.recordInFrame)
            set = AllocateDrawSet(pipeline.set);
        else
            Check(vkAllocateDescriptorSets(device_, &allocation, &set), "allocate Vulkan compute descriptors");

        size_t uniformIndex = 0;
        std::vector<VkDescriptorBufferInfo> buffers;
        std::vector<VkWriteDescriptorSet> writes;
        buffers.reserve(shader->reflection.bindings.size());
        writes.reserve(shader->reflection.bindings.size());
        for (const auto& binding : shader->reflection.bindings)
        {
            const GPUBuffer* buffer = nullptr;
            if (binding.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            {
                if (desc.constantBuffers && binding.slot < desc.constantCount)
                    buffer = desc.constantBuffers[binding.slot];
            }
            else if (binding.writable)
            {
                if (desc.uavBuffers && binding.slot < desc.uavCount)
                    buffer = desc.uavBuffers[binding.slot];
            }
            else if (desc.srvBuffers && binding.slot < desc.srvCount)
                buffer = desc.srvBuffers[binding.slot];

            const auto* native = dynamic_cast<const BufferVulkan*>(buffer);
            if (!native)
                return false;
            if (binding.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            {
                if (native->uniformBytes.empty() || native->uniformBytes.size() > maxUniformRange_)
                    return false;
                if (desc.recordInFrame)
                    buffers.push_back(Snapshot(*native));
                else
                {
                    if (uniformIndex >= computeUniforms_.size())
                        computeUniforms_.push_back(AllocateBuffer((std::max)(VkDeviceSize{256},
                            static_cast<VkDeviceSize>(native->uniformBytes.size())),
                            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostMemory));
                    auto& uniform = computeUniforms_[uniformIndex];
                    // Reallocate if an existing pooled uniform slot is smaller than the current block.
                    VkMemoryRequirements req{};
                    vkGetBufferMemoryRequirements(device_, uniform->buffer, &req);
                    if (req.size < native->uniformBytes.size())
                        uniform = AllocateBuffer(native->uniformBytes.size(), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostMemory);
                    std::memcpy(uniform->mapped, native->uniformBytes.data(), native->uniformBytes.size());
                    buffers.push_back({uniform->buffer, 0, native->uniformBytes.size()});
                    ++uniformIndex;
                }
            }
            else
            {
                const auto flag = binding.writable ? GPU_BUFFER_BIND_UNORDERED_ACCESS : GPU_BUFFER_BIND_SHADER_RESOURCE;
                if (!native->storage || native->storage->device != device_ || !(native->GetDesc().bindFlags & flag))
                    return false;
                buffers.push_back({native->storage->buffer, 0, native->GetDesc().byteSize});
            }
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = set;
            write.dstBinding = binding.binding;
            write.descriptorCount = 1;
            write.descriptorType = binding.type;
            write.pBufferInfo = &buffers.back();
            writes.push_back(write);
        }
        vkUpdateDescriptorSets(device_, static_cast<uint32>(writes.size()), writes.data(), 0, nullptr);
        const auto record = [&](VkCommandBuffer command) {
            if (desc.recordInFrame)
            {
                VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                reuse.srcAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
                reuse.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &reuse, 0, nullptr, 0, nullptr);
            }
            vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.handle);
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.layout, 0, 1, &set, 0, nullptr);
            vkCmdDispatch(command, desc.groupCountX, desc.groupCountY, desc.groupCountZ);
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        };
        if (desc.recordInFrame)
            record(frame_);
        else
            Upload(record);
        Profiler::Get().RecordComputeDispatch();
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan compute dispatch: %s", e.what());
        return false;
    }
}

Pipeline& RenderDeviceVulkan::PreparePipeline(const CVertexFactory& factory, const ShaderVulkan& vertex,
    RenderOperator::EPrimitiveType topology, bool perInstance)
{
    auto attributes = DescribeVertex(factory, vertex);
    attributes.perInstance = perInstance;
    const uint64 pixelSerial = pixel_ ? pixel_->serial : 0;
    const VkFormat colorFormat = output_.color ? output_.color->storage->format : VK_FORMAT_UNDEFINED;
    const VkFormat depthFormat = output_.depth ? output_.depth->storage->format : VK_FORMAT_UNDEFINED;
    const auto found = std::find_if(pipelines_.begin(), pipelines_.end(), [&](const auto& entry) {
        return vertex.serial == entry->vertex && pixelSerial == entry->pixel &&
            colorFormat == entry->colorFormat && depthFormat == entry->depthFormat &&
            topology == entry->topology && output_.raster == entry->raster &&
            output_.depthState == entry->depthState && output_.blendState == entry->blendState &&
            attributes == entry->input;
    });
    if (found != pipelines_.end())
        return **found;
    auto result = std::make_unique<Pipeline>(device_);
    result->vertex = vertex.serial;
    result->pixel = pixelSerial;
    result->colorFormat = colorFormat;
    result->depthFormat = depthFormat;
    result->topology = topology;
    result->raster = output_.raster;
    result->depthState = output_.depthState;
    result->blendState = output_.blendState;
    result->input = std::move(attributes);

    std::vector<VkDescriptorSetLayoutBinding> bindings;
    VkPipelineShaderStageCreateInfo stages[2]{};
    uint32 stageCount = 0;
    const std::array<const ShaderVulkan*, 2> shaders{&vertex, pixel_};
    for (size_t i = 0; i < shaders.size(); ++i)
    {
        if (!shaders[i])
            continue;
        const auto& shader = *shaders[i];
        auto& stage = stages[stageCount++];
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stage.module = shader.module;
        stage.pName = shader.reflection.entry.c_str();
        for (const auto& binding : shader.reflection.bindings)
            bindings.push_back({binding.binding, binding.type, 1, static_cast<VkShaderStageFlags>(stage.stage), nullptr});
    }
    CreatePipelineLayout(*result, bindings);

    const VkVertexInputBindingDescription stream{0, result->input.stride,
        perInstance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &stream;
    input.vertexAttributeDescriptionCount = static_cast<uint32>(result->input.fields.size());
    input.pVertexAttributeDescriptions = result->input.fields.data();
    constexpr VkPrimitiveTopology topologies[]{
        VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
        VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
        VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
    };
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = topologies[static_cast<size_t>(topology)];
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = output_.raster.fillMode == FillMode::WireFrame ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    constexpr VkCullModeFlags cull[]{VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT, VK_CULL_MODE_NONE};
    raster.cullMode = cull[static_cast<size_t>(output_.raster.cullMode)];
    raster.frontFace = output_.raster.frontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    raster.depthBiasEnable = (output_.raster.depthBias != 0 || output_.raster.slopeScaledDepthBias != 0) ?
        VK_TRUE : VK_FALSE;
    raster.depthBiasConstantFactor = static_cast<float>(output_.raster.depthBias);
    raster.depthBiasSlopeFactor = static_cast<float>(output_.raster.slopeScaledDepthBias) * 0.001f;
    raster.depthBiasClamp = 0.0f;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    samples.alphaToCoverageEnable = output_.blendState.alphaToCoverage ? VK_TRUE : VK_FALSE;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    constexpr VkCompareOp comparisons[]{VK_COMPARE_OP_NEVER, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_NOT_EQUAL,
        VK_COMPARE_OP_LESS, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_GREATER_OR_EQUAL,
        VK_COMPARE_OP_ALWAYS};
    depth.depthTestEnable = output_.depth != nullptr && output_.depthState.depthEnable;
    depth.depthWriteEnable = depth.depthTestEnable && output_.depthState.depthWrite;
    depth.depthCompareOp = comparisons[static_cast<size_t>(output_.depthState.depthFunc)];
    depth.stencilTestEnable = output_.depth != nullptr && output_.depthState.stencilEnable &&
        (BarrierAspect(depthFormat) & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    depth.front = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xff, 0xff, 0};
    depth.back = depth.front;

    constexpr VkBlendFactor blendFactors[]{
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
    };
    constexpr VkBlendOp blendOps[]{
        VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX,
    };
    VkPipelineColorBlendAttachmentState target{};
    target.blendEnable = output_.blendState.blendEnable ? VK_TRUE : VK_FALSE;
    target.srcColorBlendFactor = blendFactors[static_cast<size_t>(output_.blendState.srcBlend)];
    target.dstColorBlendFactor = blendFactors[static_cast<size_t>(output_.blendState.destBlend)];
    target.colorBlendOp = blendOps[static_cast<size_t>(output_.blendState.blendOp)];
    target.srcAlphaBlendFactor = target.srcColorBlendFactor;
    target.dstAlphaBlendFactor = target.dstColorBlendFactor;
    target.alphaBlendOp = target.colorBlendOp;
    target.colorWriteMask = output_.blendState.writeMask & 0x0F;
    VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    color.attachmentCount = output_.color ? 1u : 0u;
    color.pAttachments = output_.color ? &target : nullptr;

    constexpr VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<uint32>(std::size(states));
    dynamic.pDynamicStates = states;

    VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipeline.stageCount = stageCount;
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
    pipeline.renderPass = GetRenderPass(colorFormat, depthFormat);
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
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1536}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2048},
                {VK_DESCRIPTOR_TYPE_SAMPLER, 512}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048},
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
    info.mipmapMode = desc.filter == TextureFilter::Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = address(desc.addressU);
    info.addressModeV = address(desc.addressV);
    info.addressModeW = address(desc.addressW);
    info.minLod = 0.0f;
    info.maxLod = VK_LOD_CLAMP_NONE;
    info.maxAnisotropy = 1.0f;
    VkSampler sampler = VK_NULL_HANDLE;
    Check(vkCreateSampler(device_, &info, nullptr, &sampler), "vkCreateSampler");
    samplers_.emplace_back(desc, sampler);
    return sampler;
}

void RenderDeviceVulkan::BindDrawDescriptors(const Pipeline& pipeline)
{
    const auto set = AllocateDrawSet(pipeline.set);
    const auto count = vertex_->reflection.bindings.size() + (pixel_ ? pixel_->reflection.bindings.size() : 0);
    std::vector<VkWriteDescriptorSet> writes;
    std::vector<VkDescriptorBufferInfo> buffers;
    std::vector<VkDescriptorImageInfo> images;
    writes.reserve(count);
    buffers.reserve(count);
    images.reserve(count);
    const std::array<const ShaderVulkan*, 2> shaders{vertex_, pixel_};
    for (size_t i = 0; i < shaders.size(); ++i)
    {
        if (!shaders[i])
            continue;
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
                const auto* fallback = resource.isCube ? fallbackCubeTexture_.get() : fallbackTexture_.get();
                const auto* texture = found != bound.textures.end() && found->second ? found->second : fallback;
                if (texture->GetType() != (resource.isCube ? Texture::TP_CUBE : Texture::TP_2D))
                    throw std::runtime_error("Vulkan texture dimension mismatch");
                const ImageStorage* image = nullptr;
                if (const auto* uploaded = dynamic_cast<const TextureVulkan*>(texture))
                    image = uploaded->storage.get();
                else if (const auto* target = dynamic_cast<const RenderTargetVulkan*>(texture);
                    target && target->storage->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                {
                    image = target->storage.get();
                    if (image->device == device_ && std::find(sampledTargets_.begin(), sampledTargets_.end(),
                        target->storage) == sampledTargets_.end())
                        sampledTargets_.push_back(target->storage);
                }
                if (!image || image->device != device_)
                    throw std::runtime_error("Vulkan texture is not available for sampling");
                images.push_back({VK_NULL_HANDLE, image->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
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
    const auto& view = output_.viewport;
    if (failed_ || (!output_.color && !output_.depth) || !vertex_ || vertex_ != &shader ||
        vertex_->stage != ShaderStage::Vertex ||
        (output_.color && (!pixel_ || pixel_->stage != ShaderStage::Pixel)) ||
        (pixel_ && pixel_->stage != ShaderStage::Pixel) ||
        !op.mVertexFactory || static_cast<uint8>(op.PrimType) > static_cast<uint8>(RenderOperator::PT_TRIANGLESTRIP) ||
        op.IndexCount <= 0 || !view.extent.width || !view.extent.height)
        return false;
    const auto* geometry = dynamic_cast<const GeometryVulkan*>(op.GeometryBuffer);
    const auto* instances = dynamic_cast<const BufferVulkan*>(op.InstanceBuffer);
    if (op.InstanceBuffer)
    {
        const auto stride = op.mVertexFactory->GetStride();
        if (!instances || !instances->storage || instances->storage->device != device_ ||
            !(instances->GetDesc().bindFlags & GPU_BUFFER_BIND_VERTEX) || !stride ||
            uint64(op.FirstInstance) + op.InstanceCount > instances->GetDesc().byteSize / stride ||
            op.BaseVertexIndex < 0 || op.PrimType != RenderOperator::PT_TRIANGLESTRIP)
            return false;
        if (!op.InstanceCount)
            return true;
    }
    else if (!geometry || !geometry->vertices)
        return false;
    else if (geometry->indices)
    {
        if (op.StartIndex > geometry->indexCount ||
            static_cast<uint32>(op.IndexCount) > geometry->indexCount - op.StartIndex)
            return false;
    }
    else
    {
        if (op.BaseVertexIndex < 0 || static_cast<uint32>(op.BaseVertexIndex) > geometry->vertexCount ||
            static_cast<uint32>(op.IndexCount) > geometry->vertexCount - static_cast<uint32>(op.BaseVertexIndex))
            return false;
    }
    try
    {
        BeginOutputPass();
        const auto& pipeline = PreparePipeline(*op.mVertexFactory, *vertex_, op.PrimType, instances != nullptr);
        vkCmdBindPipeline(frame_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.handle);
        BindDrawDescriptors(pipeline);
        // A negative height preserves D3D's framebuffer orientation.
        const VkViewport viewport{static_cast<float>(view.offset.x),
            static_cast<float>(view.offset.y) + view.extent.height,
            static_cast<float>(view.extent.width), -static_cast<float>(view.extent.height), 0.0f, 1.0f};
        vkCmdSetViewport(frame_, 0, 1, &viewport);
        const auto& desc = output_.color ? output_.color->GetDesc() : output_.depth->GetDesc();
        const auto x = std::clamp<int64>(view.offset.x, 0, desc.nWidth);
        const auto y = std::clamp<int64>(view.offset.y, 0, desc.nHeight);
        const auto right = std::clamp<int64>(static_cast<int64>(view.offset.x) + view.extent.width, x, desc.nWidth);
        const auto bottom = std::clamp<int64>(static_cast<int64>(view.offset.y) + view.extent.height, y, desc.nHeight);
        const VkRect2D scissor{{static_cast<int32>(x), static_cast<int32>(y)},
            {static_cast<uint32>(right - x), static_cast<uint32>(bottom - y)}};
        vkCmdSetScissor(frame_, 0, 1, &scissor);
        vkCmdSetBlendConstants(frame_, output_.blendFactor.Ptr());
        const auto vertex = instances ? instances->storage->buffer :
            static_cast<const BufferVulkan&>(*geometry->vertices).storage->buffer;
        const VkDeviceSize start = 0;
        vkCmdBindVertexBuffers(frame_, 0, 1, &vertex, &start);
        if (instances)
        {
            vkCmdDraw(frame_, op.IndexCount, op.InstanceCount, static_cast<uint32>(op.BaseVertexIndex), op.FirstInstance);
            Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
                static_cast<std::uint32_t>(op.IndexCount), op.InstanceCount, false, true);
        }
        else if (geometry->indices)
        {
            const auto index = static_cast<const BufferVulkan&>(*geometry->indices).storage->buffer;
            vkCmdBindIndexBuffer(frame_, index, 0, geometry->indexType);
            vkCmdDrawIndexed(frame_, op.IndexCount, 1, op.StartIndex, op.BaseVertexIndex, 0);
            Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
                static_cast<std::uint32_t>(op.IndexCount), 1u, true, false);
        }
        else
        {
            vkCmdDraw(frame_, op.IndexCount, 1, static_cast<uint32>(op.BaseVertexIndex), 0);
            Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
                static_cast<std::uint32_t>(op.IndexCount), 1u, false, false);
        }
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan draw: %s", e.what());
        return false;
    }
}

void RenderDeviceVulkan::ExecuteOperator(const RenderOperator& op)
{
    if (vertex_)
        ExecuteShaderDraw(op, *vertex_);
}

RenderStateObject* RenderDeviceVulkan::CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend,
    BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable)
{
    auto state = std::make_unique<RenderStateVulkan>();
    state->kind = RenderStateVulkan::Kind::Blend;
    state->blend = {BlendEnable, SrcBlend, DestBlend, op, WriteMask, AlphaToCoverageEnable};
    return state.release();
}

void RenderDeviceVulkan::BindBlendState(RenderStateObject* handle, const Color& BlendFactor)
{
    if (const auto* state = dynamic_cast<const RenderStateVulkan*>(handle);
        state && state->kind == RenderStateVulkan::Kind::Blend)
        SetBlendState(state->blend, BlendFactor);
}

RenderStateObject* RenderDeviceVulkan::CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode,
    FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable)
{
    if (fillMode == FillMode::WireFrame && !supportsFillModeNonSolid_)
        return nullptr;
    auto state = std::make_unique<RenderStateVulkan>();
    state->kind = RenderStateVulkan::Kind::Rasterizer;
    state->raster = {FrontCounterClockwise, cullMode, fillMode, DepthBias, SlopeScaledDepthBias, AntialiasedLineEnable};
    return state.release();
}

void RenderDeviceVulkan::BindRasterizerState(RenderStateObject* handle)
{
    if (const auto* state = dynamic_cast<const RenderStateVulkan*>(handle);
        state && state->kind == RenderStateVulkan::Kind::Rasterizer)
        SetRasterizerState(state->raster);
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
    if (failed_ || !outputStack_.empty())
        return false;
    try
    {
        if (!recording_)
            BeginFrame();
        EndOutputPass();
        if (!swapchain_) CreateSwapchain();
        if (!swapchain_)
        {
            ++presentation_.skipped;
            Submit();
            return true;
        }
        uint32 index = 0;
        constexpr uint64 acquireTimeoutNs = 16000000;
        const auto acquire = vkAcquireNextImageKHR(device_, swapchain_, acquireTimeoutNs,
            imageAvailable_, VK_NULL_HANDLE, &index);
        if (acquire == VK_TIMEOUT || acquire == VK_NOT_READY)
        {
            ++presentation_.skipped;
            Submit();
            return true;
        }
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR)
        {
            ++presentation_.skipped;
            Submit();
            Check(vkDeviceWaitIdle(device_), "wait before Vulkan swapchain replacement");
            DestroySwapchain();
            return true;
        }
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
        vkCmdBlitImage(frame_, mainColor_->storage->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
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
        if (status == VK_SUCCESS || status == VK_SUBOPTIMAL_KHR)
            ++presentation_.queued;
        else
            ++presentation_.skipped;
        const bool suboptimalRebuild = !swapchainSuboptimalOk_ &&
            (status == VK_SUBOPTIMAL_KHR || acquire == VK_SUBOPTIMAL_KHR);
        if (status == VK_ERROR_OUT_OF_DATE_KHR || suboptimalRebuild)
        {
            Check(vkDeviceWaitIdle(device_), "wait before Vulkan swapchain replacement");
            DestroySwapchain();
        }
        else if (status != VK_SUBOPTIMAL_KHR)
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
            BeginOutputPass();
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
bool EnableVulkanGui(CScreen* screen) { return VulkanDevice().EnableGui(screen); }
void VulkanGuiNewFrame() { VulkanDevice().GuiStartFrame(); }
void VulkanGuiRender() { VulkanDevice().GuiDraw(); }
void VulkanGuiCleanup() { VulkanDevice().GuiEnd(); }

} // namespace Aurora
