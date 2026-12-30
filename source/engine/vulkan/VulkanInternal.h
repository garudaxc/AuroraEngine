#pragma once

#include "vulkan/VulkanRenderer.h"
#include "vulkan/VulkanShaderReflection.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/FrameCapture.h"
#include "Render/RHI/Renderer.h"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32) && !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
#define GA_VULKAN_RAY_TRACING 1
#else
#define GA_VULKAN_RAY_TRACING 0
#endif

namespace Aurora
{
namespace VulkanDetail
{

constexpr auto ColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto DepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr auto HostMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr VkPipelineStageFlags PresentTransferStage = VK_PIPELINE_STAGE_TRANSFER_BIT;

inline VkFormat MapVulkanFormat(Surface::Format format)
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
    case Surface::FMT_R16G16F: return VK_FORMAT_R16G16_SFLOAT;
    case Surface::FMT_ASTC_4x4_UNORM: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    case Surface::FMT_ASTC_4x4_SRGB: return VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
    case Surface::FMT_ASTC_6x6_UNORM: return VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
    case Surface::FMT_ASTC_6x6_SRGB: return VK_FORMAT_ASTC_6x6_SRGB_BLOCK;
    case Surface::FMT_BC7_UNORM: return VK_FORMAT_BC7_UNORM_BLOCK;
    case Surface::FMT_BC7_SRGB: return VK_FORMAT_BC7_SRGB_BLOCK;
    case Surface::FMT_BC1_UNORM: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case Surface::FMT_BC1_SRGB: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case Surface::FMT_BC4_UNORM: return VK_FORMAT_BC4_UNORM_BLOCK;
    case Surface::FMT_BC5_UNORM: return VK_FORMAT_BC5_UNORM_BLOCK;
    case Surface::FMT_R16_UNORM: return VK_FORMAT_R16_UNORM;
    case Surface::FMT_R8_UNORM: return VK_FORMAT_R8_UNORM;
    default: return VK_FORMAT_UNDEFINED;
    }
}

inline uint32 BytesPerPixelVulkan(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R16G16B16A16_UNORM: return 8;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D24_UNORM_S8_UINT: return 4;
    case VK_FORMAT_R8_UNORM: return 1;
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_D16_UNORM: return 2;
    default: return 0;
    }
}

inline uint16 FloatToHalf(float value)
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

inline void Check(VkResult result, const char* operation)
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
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

struct ImageStorage
{
    explicit ImageStorage(std::shared_ptr<VulkanDeviceLifetime> ctx)
        : lifetime(std::move(ctx)), device(lifetime->device) {}
    ~ImageStorage()
    {
        for (VkImageView mv : mipViews)
        {
            if (mv) vkDestroyImageView(device, mv, nullptr);
        }
        if (view) vkDestroyImageView(device, view, nullptr);
        if (image) vkDestroyImage(device, image, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
    }
    void SetAllLayouts(VkImageLayout newLayout)
    {
        layout = newLayout;
        if (!mipLayouts.empty())
            std::fill(mipLayouts.begin(), mipLayouts.end(), newLayout);
    }
    std::shared_ptr<VulkanDeviceLifetime> lifetime;
    VkDevice device;
    VkImage image = VK_NULL_HANDLE;
    bool debugNamed = false;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    std::vector<VkImageView> mipViews;
    std::vector<VkImageLayout> mipLayouts;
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

// Names often point at temporary caller storage. Copy only when tracing.
struct CaptureLabel
{
    char text[56]{};
    void Set(const char* name) noexcept
    {
        const size_t size = (std::min)(sizeof(text) - 1, std::strlen(name));
        std::memcpy(text, name, size);
        text[size] = 0;
    }
};

struct OutputState
{
    RenderTargetVulkan* color = nullptr;
    RenderTargetVulkan* depth = nullptr;
    VkRect2D viewport{};
    CaptureLabel passLabel;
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
    TextureVulkan(const Desc& desc, Type type, std::shared_ptr<ImageStorage> image)
        : Texture(desc), storage(std::move(image))
    {
        type_ = type;
    }
    std::shared_ptr<ImageStorage> storage;
};

struct BufferVulkan final : GPUBuffer
{
    explicit BufferVulkan(const GPUBufferDesc& desc) : GPUBuffer(desc) {}
    uint64 lastComputeWrite = 0;
    std::unique_ptr<BufferStorage> storage;
    std::vector<uint8> uniformBytes;
};

struct GeometryVulkan final : CGPUGeometryBuffer
{
    GPUBuffer* GetVertexBuffer() override { return vertices.get(); }
    const GPUBuffer* GetVertexBuffer() const override { return vertices.get(); }
    GPUBuffer* GetIndexBuffer() override { return indices.get(); }
    const GPUBuffer* GetIndexBuffer() const override { return indices.get(); }
    uint32 GetVertexCount() const override { return vertexCount; }
    uint32 GetIndexCount() const override { return indexCount; }
    std::unique_ptr<GPUBuffer> vertices, indices;
    uint32 vertexCount = 0;
    uint32 indexCount = 0;
    VkIndexType indexType = VK_INDEX_TYPE_UINT32;
};

struct ShaderVulkan final : GPUShaderObject
{
    // A pipeline may outlive its modules until the commands using it finish.
    // Serial numbers stay unique, so no bytecode copies or hash keys are needed.
    struct Lifetime {};
    const std::shared_ptr<Lifetime> token = std::make_shared<Lifetime>();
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
    uint32 instanceStride = 0;
    bool perInstance = false;
    bool hasInstanceStream = false;
    std::vector<VkVertexInputAttributeDescription> fields;
    bool operator==(const VertexInput& rhs) const
    {
        return stride == rhs.stride && instanceStride == rhs.instanceStride &&
            perInstance == rhs.perInstance && hasInstanceStream == rhs.hasInstanceStream &&
            fields.size() == rhs.fields.size() &&
            std::equal(fields.begin(), fields.end(), rhs.fields.begin(), [](const auto& a, const auto& b) {
                return a.location == b.location && a.binding == b.binding &&
                    a.format == b.format && a.offset == b.offset;
            });
    }
};

inline VertexInput DescribeVertex(const CVertexFactory& factory, const ShaderVulkan& shader)
{
    constexpr const char* semantics[]{"POSITION", "NORMAL", "COLOR", "TEXCOORD", "TANGENT",
        "BINORMAL", "BLENDINDICES", "BLENDWEIGHT"};
    constexpr VkFormat formats[]{
        VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT,
        VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16_UINT, VK_FORMAT_R32_UINT,
    };
    VertexInput result{factory.GetStride(), factory.GetInstanceStride(), false, false, {}};
    uint32 offsets[2]{0, 0};
    for (const auto& item : factory.mVertexLayouts)
    {
        if (item.type >= std::size(formats) || item.usage >= std::size(semantics) || item.inputSlot > 1)
            throw std::runtime_error("unsupported Vulkan vertex attribute");
        const uint32 slot = item.inputSlot;
        if (slot == 1 || item.instanceStepRate > 0)
            result.hasInstanceStream = true;
        const std::string name = semantics[item.usage];
        const auto indexed = name + std::to_string(item.usageIndex);
        const auto& inputs = shader.reflection.inputs;
        const auto found = std::find_if(inputs.begin(), inputs.end(), [&](const VulkanShaderInput& in) {
            return in.semantic == indexed || (!item.usageIndex && in.semantic == name);
        });
        if (found != inputs.end())
            result.fields.push_back({found->location, slot, formats[item.type], offsets[slot]});
        offsets[slot] += CGeometry::GetSizeOfType(static_cast<Vertex::ElemType>(item.type));
    }
    if (offsets[0] > result.stride || (result.hasInstanceStream && offsets[1] > result.instanceStride) ||
        result.fields.size() != shader.reflection.inputs.size())
        throw std::runtime_error("vertex layout does not match SPIR-V inputs");
    return result;
}

struct Pipeline
{
    Pipeline(VkDevice device, const ShaderVulkan& primary, const ShaderVulkan* fragment = nullptr)
        : device(device), vertex(primary.serial), pixel(fragment ? fragment->serial : 0),
          primaryOwner(primary.token)
    {
        if (fragment) pixelOwner = fragment->token;
    }
    bool Expired() const { return primaryOwner.expired() || (pixel && pixelOwner.expired()); }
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
    std::weak_ptr<ShaderVulkan::Lifetime> primaryOwner, pixelOwner;
};

struct Bindings
{
    std::map<uint32, const BufferVulkan*> uniforms;
    std::map<uint32, const Texture*> textures;
    std::map<uint32, SamplerDesc> samplers;
};

#if GA_VULKAN_RAY_TRACING
struct VulkanRayTracingFunctions
{
    PFN_vkCreateAccelerationStructureKHR vkCreateAccelerationStructureKHR = nullptr;
    PFN_vkDestroyAccelerationStructureKHR vkDestroyAccelerationStructureKHR = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR vkGetAccelerationStructureBuildSizesKHR = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR vkGetAccelerationStructureDeviceAddressKHR = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR vkCmdBuildAccelerationStructuresKHR = nullptr;
    PFN_vkGetBufferDeviceAddress vkGetBufferDeviceAddress = nullptr;
};

struct BLASVulkan final : RayTracingBLAS
{
    BLASVulkan(std::shared_ptr<VulkanDeviceLifetime> ctx, PFN_vkDestroyAccelerationStructureKHR destroyFn)
        : lifetime(std::move(ctx)), device(lifetime->device), destroy(destroyFn) {}
    ~BLASVulkan() override
    {
        if (handle && destroy)
            destroy(device, handle, nullptr);
    }
    std::shared_ptr<VulkanDeviceLifetime> lifetime;
    VkDevice device;
    PFN_vkDestroyAccelerationStructureKHR destroy;
    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
    VkDeviceAddress deviceAddress = 0;
    std::unique_ptr<BufferStorage> storage;
    std::unique_ptr<BufferStorage> scratch;
    VkDeviceSize scratchSize = 0;
    bool allowUpdate = false;
};

struct TLASVulkan final : RayTracingTLAS
{
    TLASVulkan(std::shared_ptr<VulkanDeviceLifetime> ctx, PFN_vkDestroyAccelerationStructureKHR destroyFn)
        : lifetime(std::move(ctx)), device(lifetime->device), destroy(destroyFn) {}
    ~TLASVulkan() override
    {
        if (handle && destroy)
            destroy(device, handle, nullptr);
    }
    std::shared_ptr<VulkanDeviceLifetime> lifetime;
    VkDevice device;
    PFN_vkDestroyAccelerationStructureKHR destroy;
    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
    std::unique_ptr<BufferStorage> storage;
    std::unique_ptr<BufferStorage> scratch;
    std::unique_ptr<BufferStorage> instanceBuffer;
    uint32 maxInstances = 0;
    VkDeviceSize scratchSize = 0;
};
#endif

inline VkImageAspectFlags BarrierAspect(VkFormat format)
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

inline void ImageBarrier(VkCommandBuffer command, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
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

inline ImageAccess TargetAccess(VkImageLayout layout)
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
        return {VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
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

inline void TransitionTargetMip(VkCommandBuffer command, ImageStorage& image, uint32 mipLevel, VkImageLayout newLayout)
{
    if (mipLevel >= image.mipLevels)
        return;
    if (image.mipLayouts.size() != image.mipLevels)
        image.mipLayouts.assign(image.mipLevels, image.layout == VK_IMAGE_LAYOUT_MAX_ENUM ? VK_IMAGE_LAYOUT_UNDEFINED : image.layout);
    const VkImageLayout oldLayout = image.mipLayouts[mipLevel];
    if (oldLayout == newLayout && newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        return;
    const auto before = TargetAccess(oldLayout);
    const auto after = TargetAccess(newLayout);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = before.access;
    barrier.dstAccessMask = after.access;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.image;
    barrier.subresourceRange = {BarrierAspect(image.format), mipLevel, 1, 0, image.arrayLayers};
    vkCmdPipelineBarrier(command, before.stages, after.stages, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    image.mipLayouts[mipLevel] = newLayout;
    const bool allSame = std::all_of(image.mipLayouts.begin(), image.mipLayouts.end(),
        [newLayout](VkImageLayout l) { return l == newLayout; });
    image.layout = allSame ? newLayout : VK_IMAGE_LAYOUT_MAX_ENUM;
}

inline void TransitionTarget(VkCommandBuffer command, ImageStorage& image, VkImageLayout layout)
{
    if (image.layout == VK_IMAGE_LAYOUT_MAX_ENUM && image.mipLevels > 1)
    {
        for (uint32 mip = 0; mip < image.mipLevels; ++mip)
            TransitionTargetMip(command, image, mip, layout);
        image.layout = layout;
        return;
    }
    if (image.layout == layout && layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        return;
    const auto before = TargetAccess(image.layout);
    const auto after = TargetAccess(layout);
    ImageBarrier(command, image.image, image.layout, layout, before.stages, after.stages, before.access, after.access,
        BarrierAspect(image.format), image.mipLevels, image.arrayLayers);
    image.SetAllLayouts(layout);
}

inline uint64 PackDepthState(const DepthStencilDesc& d)
{
    return (d.depthEnable ? 1ull : 0ull) | (d.depthWrite ? 2ull : 0ull) |
        (static_cast<uint64>(d.depthFunc) << 2) | (d.stencilEnable ? 64ull : 0ull);
}

inline uint64 PackRasterState(const RasterizerDesc& r)
{
    return (r.frontCounterClockwise ? 1ull : 0ull) | (static_cast<uint64>(r.cullMode) << 1) |
        (static_cast<uint64>(r.fillMode) << 3) | (r.antialiasedLine ? 16ull : 0ull) |
        ((static_cast<uint64>(static_cast<uint32>(r.depthBias)) & 0xffffffull) << 8) |
        ((static_cast<uint64>(static_cast<uint32>(r.slopeScaledDepthBias)) & 0xffffffffull) << 32);
}

inline uint64 PackBlendState(const BlendDesc& b, const Color& f)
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
    RenderDeviceCaps GetCapabilities() const override;
    bool SupportsCompute() const override { return supportsCompute_; }
#if GA_VULKAN_RAY_TRACING
    bool SupportsRayTracing() const override { return supportsRayTracing_; }
    std::unique_ptr<RayTracingBLAS> CreateRayTracingBLAS(const RayTracingGeometryDesc& desc) override;
    bool UpdateRayTracingBLAS(RayTracingBLAS& blas, const RayTracingGeometryDesc& desc, bool recordInFrame = true) override;
    std::unique_ptr<RayTracingTLAS> CreateRayTracingTLAS(uint32 maxInstances) override;
    bool UpdateRayTracingTLAS(RayTracingTLAS& tlas, const RayTracingInstanceDesc* instances, uint32 instanceCount,
        bool recordInFrame = true) override;
#endif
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
    void PushDebugGroup(const char* name) override;
    void PopDebugGroup() override;
    std::unique_ptr<Texture> CreateTexture2D(const Texture::Desc&, const Texture::InitialData&) override;
    std::unique_ptr<Texture> CreateTexture2DMips(const Texture::Desc&, const Texture::InitialData*,
        size_t mipCount, bool generateMips = false) override;
    bool SupportsTextureFormat(Surface::Format) const override;
    std::unique_ptr<Texture> CreateTextureCube(const Texture::Desc&, const Texture::InitialData*, size_t) override;
    std::unique_ptr<Texture> CreateTexture2DArray(const Texture::Desc&, const Texture::InitialData*, size_t) override;
    std::unique_ptr<Texture> CreateUploadTexture(const Texture::Desc&) override;
    bool UploadTextureRows(Texture&,uint32 mip,uint32 first,uint32 rows,const Texture::InitialData&) override;
    bool UpdateTexture2D(Texture&, uint mipLevel, const Texture::InitialData&) override;
    bool ReadTextureMip(const Texture&, uint32, void*, size_t) override;
    std::unique_ptr<GPUBuffer> CreateBuffer(const GPUBufferDesc&, const void*) override;
    bool UpdateBuffer(GPUBuffer&, const void*, size_t) override;
    bool ReadBuffer(const GPUBuffer&, void*, size_t) override;
    std::unique_ptr<Texture> CreateComputeTexture(const Texture::Desc&) override;
    bool DispatchTextures(const TextureDispatch*, size_t, double*) override;
    bool DispatchCompute(const ComputeDispatchDesc&) override;
    void MarkFrameStage(uint32 stage) override;
    bool GetFrameStageTimes(std::array<double, 3>& times) override;
    uint64 BeginGpuInterval() override;
    void EndGpuInterval(uint64 id) override;
    bool TryGpuInterval(uint64 id,double& ms) override;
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
    bool ExecuteShaderDrawIndirect(const IndirectDrawDesc&, const GPUShaderObject&) override;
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
#if GA_VULKAN_RAY_TRACING
    void QueryRayTracingSupport(VkPhysicalDevice physical, const std::vector<VkExtensionProperties>& extensions);
    void LoadRayTracingFunctions();
    VkDeviceAddress GetBufferDeviceAddress(VkBuffer buffer) const;
    bool FillTriangleGeometry(const RayTracingGeometryDesc& desc, VkAccelerationStructureGeometryKHR& geometry,
        uint32& primitiveCount, uint32& primitiveOffset, uint32& maxVertex) const;
    VkDeviceAddress AlignScratchAddress(VkBuffer buffer) const;
#endif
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
    void BeginOutputPass(const char* label = nullptr);
    void EndOutputPass();
    void BeginLabel(VkCommandBuffer command, const char* name) const;
    void EndLabel(VkCommandBuffer command) const;
    void NameImage(ImageStorage& image, const char* pass, const char* role, uint32 index = 0) const;
    void ClearOutput(int mask, const Color&, float);
    VkResult Submit(VkSemaphore wait = VK_NULL_HANDLE, VkSemaphore signal = VK_NULL_HANDLE,
        const VkPresentInfoKHR* present = nullptr);
    Pipeline& PreparePipeline(const CVertexFactory&, const ShaderVulkan&, RenderOperator::EPrimitiveType, bool perInstance);
    Pipeline& PrepareComputePipeline(const ShaderVulkan&);
    void RetireExpiredPipelines();
    void CreatePipelineLayout(Pipeline&, const std::vector<VkDescriptorSetLayoutBinding>&);
    VkDescriptorSet AllocateDrawSet(VkDescriptorSetLayout);
    VkDescriptorBufferInfo Snapshot(const BufferVulkan&);
    VkSampler GetSampler(const SamplerDesc&);
    void BindDrawDescriptors(const Pipeline&);
    void RebuildGuiRenderer();
    bool BeginCaptureQueries(VkCommandBuffer command, bool upload) noexcept;
    void CaptureBoundary(const char* name) noexcept;
    void ReadCaptureQueries(uint32 first, uint32 count, const char* uploadName = nullptr) noexcept;
    template<class Record> void Upload(Record&& record, const char* name = nullptr);

    std::shared_ptr<VulkanDeviceLifetime> lifetime_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
    PFN_vkCmdBeginDebugUtilsLabelEXT beginLabel_ = nullptr;
    PFN_vkCmdEndDebugUtilsLabelEXT endLabel_ = nullptr;
    PFN_vkSetDebugUtilsObjectNameEXT setName_ = nullptr;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_{};
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32 family_ = 0;
    bool supportsCompute_ = false;
    bool supportsDrawIndirectFirstInstance_ = false;
    bool supportsMultiDrawIndirect_ = false;
    bool supportsFillModeNonSolid_ = false;
    bool swapchainSuboptimalOk_ = false;
    bool supportsAnisotropy_ = false;
    float maxSamplerAnisotropy_ = 1.0f;
    bool supportsAstcLdr_ = false;
    bool supportsBc_ = false;
#if GA_VULKAN_RAY_TRACING
    bool supportsRayTracing_ = false;
    uint32 instanceApiVersion_ = VK_API_VERSION_1_1;
    uint32 deviceApiVersion_ = VK_API_VERSION_1_1;
    VkDeviceSize minScratchAlignment_ = 256;
    VulkanRayTracingFunctions rtFn_{};
#endif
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
    std::vector<std::unique_ptr<BufferStorage>> streamingUploads_;
    VkExtent2D extent_{}, swapExtent_{};
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkSemaphore imageAvailable_ = VK_NULL_HANDLE;
    std::vector<VkImage> swapImages_;
    std::vector<VkSemaphore> renderFinished_;
    Framebuffer* activeFramebuffer_ = nullptr;
    bool recording_ = false;
    uint64 recordingSerial_ = 0;
    bool failed_ = false;
    bool extendedStorage_ = false;
    uint32 timestampBits_ = 0;
    PresentationStats presentation_;
    double timestampPeriod_ = 0;
    // A standalone upload can run while frame_ is still recording. Its two
    // query slots must not alias either the frame or the profiler's view tokens.
    static constexpr uint32 CaptureSlots = 129;
    VkQueryPool capturePool_ = VK_NULL_HANDLE;
    uint32 captureCount_ = 0, captureSubmit_ = 0;
    std::array<CaptureLabel, CaptureSlots> captureLabels_;
    VkQueryPool frameStamps_ = VK_NULL_HANDLE;
    static constexpr uint32 IntervalCount=32;
    VkQueryPool intervalPool_=VK_NULL_HANDLE;
    uint64 intervalSerial_=0,submittedInterval_=0;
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
    std::unique_ptr<Texture> fallbackTextureArray_;
    VkDescriptorPool guiPool_ = VK_NULL_HANDLE;
    ImGuiContext* gui_ = nullptr;
    bool guiRendererReady_ = false;
};

template<class Record>
void RenderDeviceVulkan::Upload(Record&& record, const char* name)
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
        const bool capture = FrameCapture::Active();
        const bool queries = capture && BeginCaptureQueries(command, true);
        record(command);
        if (queries)
            vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, capturePool_, CaptureSlots + 1);
        Check(vkEndCommandBuffer(command), "end Vulkan upload");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        auto start = capture ? FrameCapture::NowNs() : 0;
        const auto submitted = vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE);
        if (capture) FrameCapture::Cpu("Vk.UploadSubmit", start);
        Check(submitted, "submit Vulkan upload");
        start = capture ? FrameCapture::NowNs() : 0;
        const auto waited = vkQueueWaitIdle(queue_);
        if (capture) FrameCapture::Cpu("Vk.UploadWaitIdle", start);
        Check(waited, "wait for Vulkan upload");
        if (queries) ReadCaptureQueries(CaptureSlots, 2, name && *name ? name : "Upload");
    }
    catch (...)
    {
        vkFreeCommandBuffers(device_, commands_, 1, &command);
        throw;
    }
    vkFreeCommandBuffers(device_, commands_, 1, &command);
}

inline RenderDeviceVulkan& VulkanDevice()
{
    return static_cast<RenderDeviceVulkan&>(*GRenderDevice);
}

} // namespace VulkanDetail
} // namespace Aurora
