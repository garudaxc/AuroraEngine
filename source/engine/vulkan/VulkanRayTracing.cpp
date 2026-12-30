#include "vulkan/VulkanInternal.h"
#include "Render/RHI/RenderProfile.h"
#include "Core/EngineCVars.h"

#if GA_VULKAN_RAY_TRACING

namespace Aurora
{
namespace VulkanDetail
{
namespace
{

bool HasExtension(const std::vector<VkExtensionProperties>& extensions, const char* name)
{
    return std::any_of(extensions.begin(), extensions.end(), [name](const VkExtensionProperties& ext) {
        return std::strcmp(ext.extensionName, name) == 0;
    });
}

VkTransformMatrixKHR ToVkTransform(const Matrix4f& m)
{
    // Aurora::Matrix4f uses row-vector convention (translation in row 4: _41, _42, _43).
    // VkTransformMatrixKHR is row-major 3x4 for column-vector transforms (translation in column 4).
    VkTransformMatrixKHR t{};
    t.matrix[0][0] = m._11; t.matrix[0][1] = m._21; t.matrix[0][2] = m._31; t.matrix[0][3] = m._41;
    t.matrix[1][0] = m._12; t.matrix[1][1] = m._22; t.matrix[1][2] = m._32; t.matrix[1][3] = m._42;
    t.matrix[2][0] = m._13; t.matrix[2][1] = m._23; t.matrix[2][2] = m._33; t.matrix[2][3] = m._43;
    return t;
}

} // namespace

void RenderDeviceVulkan::QueryRayTracingSupport(VkPhysicalDevice physical,
    const std::vector<VkExtensionProperties>& extensions)
{
    supportsRayTracing_ = false;
    if (IsMobileRender() || !VulkanRayTracingEnabled())
        return;
    if (instanceApiVersion_ < VK_API_VERSION_1_2 || deviceApiVersion_ < VK_API_VERSION_1_2)
        return;
    if (!HasExtension(extensions, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) ||
        !HasExtension(extensions, VK_KHR_RAY_QUERY_EXTENSION_NAME) ||
        !HasExtension(extensions, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME))
        return;

    VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceVulkan12Features vk12Features{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    asFeatures.pNext = &rayQueryFeatures;
    vk12Features.pNext = &asFeatures;
    VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features2.pNext = &vk12Features;
    vkGetPhysicalDeviceFeatures2(physical, &features2);

    if (!vk12Features.bufferDeviceAddress || !asFeatures.accelerationStructure || !rayQueryFeatures.rayQuery)
        return;

    VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props2.pNext = &asProps;
    vkGetPhysicalDeviceProperties2(physical, &props2);
    minScratchAlignment_ = (std::max)(VkDeviceSize{1},
        static_cast<VkDeviceSize>(asProps.minAccelerationStructureScratchOffsetAlignment));
    supportsRayTracing_ = true;
}

void RenderDeviceVulkan::LoadRayTracingFunctions()
{
    rtFn_.vkCreateAccelerationStructureKHR = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
        vkGetDeviceProcAddr(device_, "vkCreateAccelerationStructureKHR"));
    rtFn_.vkDestroyAccelerationStructureKHR = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
        vkGetDeviceProcAddr(device_, "vkDestroyAccelerationStructureKHR"));
    rtFn_.vkGetAccelerationStructureBuildSizesKHR = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
        vkGetDeviceProcAddr(device_, "vkGetAccelerationStructureBuildSizesKHR"));
    rtFn_.vkGetAccelerationStructureDeviceAddressKHR = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
        vkGetDeviceProcAddr(device_, "vkGetAccelerationStructureDeviceAddressKHR"));
    rtFn_.vkCmdBuildAccelerationStructuresKHR = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
        vkGetDeviceProcAddr(device_, "vkCmdBuildAccelerationStructuresKHR"));
    rtFn_.vkGetBufferDeviceAddress = reinterpret_cast<PFN_vkGetBufferDeviceAddress>(
        vkGetDeviceProcAddr(device_, "vkGetBufferDeviceAddress"));

    if (!rtFn_.vkCreateAccelerationStructureKHR || !rtFn_.vkDestroyAccelerationStructureKHR ||
        !rtFn_.vkGetAccelerationStructureBuildSizesKHR || !rtFn_.vkGetAccelerationStructureDeviceAddressKHR ||
        !rtFn_.vkCmdBuildAccelerationStructuresKHR || !rtFn_.vkGetBufferDeviceAddress)
    {
        supportsRayTracing_ = false;
        if (GLog)
            GLog->Warning("Vulkan ray tracing function pointers missing; disabling ray tracing.");
    }
}

VkDeviceAddress RenderDeviceVulkan::GetBufferDeviceAddress(VkBuffer buffer) const
{
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = buffer;
    return rtFn_.vkGetBufferDeviceAddress(device_, &info);
}

VkDeviceAddress RenderDeviceVulkan::AlignScratchAddress(VkBuffer buffer) const
{
    const VkDeviceAddress raw = GetBufferDeviceAddress(buffer);
    const VkDeviceAddress align = minScratchAlignment_;
    return (raw + align - 1) & ~(align - 1);
}

bool RenderDeviceVulkan::FillTriangleGeometry(const RayTracingGeometryDesc& desc,
    VkAccelerationStructureGeometryKHR& geometry, uint32& primitiveCount, uint32& primitiveOffset,
    uint32& maxVertex) const
{
    const auto* geom = dynamic_cast<const GeometryVulkan*>(desc.geometry);
    if (!geom || !geom->vertices || !desc.vertexStride || desc.vertexCount == 0)
        return false;
    const auto* vb = static_cast<const BufferVulkan*>(geom->vertices.get());
    if (!vb->storage || vb->storage->device != device_)
        return false;

    const VkDeviceAddress vbAddress = GetBufferDeviceAddress(vb->storage->buffer) + desc.positionOffset;
    geometry = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geometry.flags = desc.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;

    auto& tris = geometry.geometry.triangles;
    tris.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    tris.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    tris.vertexData.deviceAddress = vbAddress;
    tris.vertexStride = desc.vertexStride;
    maxVertex = desc.vertexCount - 1;
    tris.maxVertex = maxVertex;

    if (geom->indices && desc.indexCount > 0)
    {
        const auto* ib = static_cast<const BufferVulkan*>(geom->indices.get());
        if (!ib->storage || ib->storage->device != device_)
            return false;
        const uint32 indexStride = geom->indexType == VK_INDEX_TYPE_UINT16 ? 2u : 4u;
        tris.indexType = geom->indexType;
        tris.indexData.deviceAddress = GetBufferDeviceAddress(ib->storage->buffer);
        primitiveCount = desc.indexCount / 3;
        primitiveOffset = desc.firstIndex * indexStride;
    }
    else
    {
        tris.indexType = VK_INDEX_TYPE_NONE_KHR;
        primitiveCount = desc.vertexCount / 3;
        primitiveOffset = 0;
    }
    return primitiveCount > 0;
}

std::unique_ptr<RayTracingBLAS> RenderDeviceVulkan::CreateRayTracingBLAS(const RayTracingGeometryDesc& desc)
{
    if (!supportsRayTracing_ || failed_)
        return {};
    try
    {
        VkAccelerationStructureGeometryKHR geometry{};
        uint32 primitiveCount = 0;
        uint32 primitiveOffset = 0;
        uint32 maxVertex = 0;
        if (!FillTriangleGeometry(desc, geometry, primitiveCount, primitiveOffset, maxVertex))
            return {};

        VkBuildAccelerationStructureFlagsKHR buildFlags = desc.allowUpdate
            ? (VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
               VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR)
            : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;

        VkAccelerationStructureBuildGeometryInfoKHR buildInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        buildInfo.flags = buildFlags;
        buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        buildInfo.geometryCount = 1;
        buildInfo.pGeometries = &geometry;

        VkAccelerationStructureBuildSizesInfoKHR sizes{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        rtFn_.vkGetAccelerationStructureBuildSizesKHR(
            device_, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, &primitiveCount, &sizes);

        auto blas = std::make_unique<BLASVulkan>(lifetime_, rtFn_.vkDestroyAccelerationStructureKHR);
        blas->allowUpdate = desc.allowUpdate;
        blas->storage = AllocateBuffer(sizes.accelerationStructureSize,
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        VkAccelerationStructureCreateInfoKHR createInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        createInfo.buffer = blas->storage->buffer;
        createInfo.size = sizes.accelerationStructureSize;
        createInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        Check(rtFn_.vkCreateAccelerationStructureKHR(device_, &createInfo, nullptr, &blas->handle),
            "vkCreateAccelerationStructureKHR (BLAS)");

        const VkDeviceSize neededScratch = desc.allowUpdate
            ? (std::max)(sizes.buildScratchSize, sizes.updateScratchSize)
            : sizes.buildScratchSize;
        blas->scratchSize = neededScratch;
        blas->scratch = AllocateBuffer(neededScratch + minScratchAlignment_,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        buildInfo.dstAccelerationStructure = blas->handle;
        buildInfo.scratchData.deviceAddress = AlignScratchAddress(blas->scratch->buffer);

        VkAccelerationStructureBuildRangeInfoKHR range{};
        range.primitiveCount = primitiveCount;
        range.primitiveOffset = primitiveOffset;
        const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;

        if (recording_)
        {
            EndOutputPass();
            Submit();
        }
        Upload([&](VkCommandBuffer command) {
            VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            pre.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            pre.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &pre, 0, nullptr, 0, nullptr);

            rtFn_.vkCmdBuildAccelerationStructuresKHR(command, 1, &buildInfo, &pRange);

            VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            post.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            post.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0, 1, &post, 0, nullptr, 0, nullptr);
        });

        VkAccelerationStructureDeviceAddressInfoKHR addrInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        addrInfo.accelerationStructure = blas->handle;
        blas->deviceAddress = rtFn_.vkGetAccelerationStructureDeviceAddressKHR(device_, &addrInfo);
        if (!desc.allowUpdate)
            blas->scratch.reset();
        return blas;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan CreateRayTracingBLAS: %s", e.what());
        return {};
    }
}

bool RenderDeviceVulkan::UpdateRayTracingBLAS(RayTracingBLAS& blasBase, const RayTracingGeometryDesc& desc,
    bool recordInFrame)
{
    if (!supportsRayTracing_ || failed_ || !outputStack_.empty())
        return false;
    auto* blas = dynamic_cast<BLASVulkan*>(&blasBase);
    if (!blas || !blas->handle || blas->device != device_ || !blas->allowUpdate || !blas->scratch)
        return false;
    try
    {
        VkAccelerationStructureGeometryKHR geometry{};
        uint32 primitiveCount = 0;
        uint32 primitiveOffset = 0;
        uint32 maxVertex = 0;
        if (!FillTriangleGeometry(desc, geometry, primitiveCount, primitiveOffset, maxVertex))
            return false;

        VkAccelerationStructureBuildGeometryInfoKHR buildInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
            VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
        buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
        buildInfo.srcAccelerationStructure = blas->handle;
        buildInfo.dstAccelerationStructure = blas->handle;
        buildInfo.geometryCount = 1;
        buildInfo.pGeometries = &geometry;
        buildInfo.scratchData.deviceAddress = AlignScratchAddress(blas->scratch->buffer);

        VkAccelerationStructureBuildRangeInfoKHR range{};
        range.primitiveCount = primitiveCount;
        range.primitiveOffset = primitiveOffset;
        const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;

        const auto record = [&](VkCommandBuffer command) {
            VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            pre.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            pre.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(command,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                0, 1, &pre, 0, nullptr, 0, nullptr);

            rtFn_.vkCmdBuildAccelerationStructuresKHR(command, 1, &buildInfo, &pRange);

            VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            post.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            post.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0, 1, &post, 0, nullptr, 0, nullptr);
        };

        if (recordInFrame)
        {
            BeginFrame();
            EndOutputPass();
            record(frame_);
        }
        else
        {
            if (recording_)
            {
                EndOutputPass();
                Submit();
            }
            Upload(record);
        }
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan UpdateRayTracingBLAS: %s", e.what());
        return false;
    }
}

std::unique_ptr<RayTracingTLAS> RenderDeviceVulkan::CreateRayTracingTLAS(uint32 maxInstances)
{
    if (!supportsRayTracing_ || failed_ || maxInstances == 0)
        return {};
    try
    {
        auto tlas = std::make_unique<TLASVulkan>(lifetime_, rtFn_.vkDestroyAccelerationStructureKHR);
        tlas->maxInstances = maxInstances;
        tlas->instanceBuffer = AllocateBuffer(
            static_cast<VkDeviceSize>(maxInstances) * sizeof(VkAccelerationStructureInstanceKHR),
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            HostMemory);

        VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        geometry.geometry.instances.arrayOfPointers = VK_FALSE;
        geometry.geometry.instances.data.deviceAddress = GetBufferDeviceAddress(tlas->instanceBuffer->buffer);

        VkAccelerationStructureBuildGeometryInfoKHR buildInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        buildInfo.geometryCount = 1;
        buildInfo.pGeometries = &geometry;

        VkAccelerationStructureBuildSizesInfoKHR sizes{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        rtFn_.vkGetAccelerationStructureBuildSizesKHR(
            device_, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, &maxInstances, &sizes);

        tlas->storage = AllocateBuffer(sizes.accelerationStructureSize,
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        VkAccelerationStructureCreateInfoKHR createInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        createInfo.buffer = tlas->storage->buffer;
        createInfo.size = sizes.accelerationStructureSize;
        createInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        Check(rtFn_.vkCreateAccelerationStructureKHR(device_, &createInfo, nullptr, &tlas->handle),
            "vkCreateAccelerationStructureKHR (TLAS)");

        tlas->scratchSize = sizes.buildScratchSize;
        tlas->scratch = AllocateBuffer(sizes.buildScratchSize + minScratchAlignment_,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        return tlas;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan CreateRayTracingTLAS: %s", e.what());
        return {};
    }
}

bool RenderDeviceVulkan::UpdateRayTracingTLAS(RayTracingTLAS& tlasBase, const RayTracingInstanceDesc* instances,
    uint32 instanceCount, bool recordInFrame)
{
    if (!supportsRayTracing_ || failed_ || !outputStack_.empty())
        return false;
    auto* tlas = dynamic_cast<TLASVulkan*>(&tlasBase);
    if (!tlas || !tlas->handle || tlas->device != device_ || instanceCount > tlas->maxInstances ||
        (instanceCount > 0 && !instances))
        return false;
    try
    {
        auto* dst = static_cast<VkAccelerationStructureInstanceKHR*>(tlas->instanceBuffer->mapped);
        for (uint32 i = 0; i < instanceCount; ++i)
        {
            const auto* blas = dynamic_cast<const BLASVulkan*>(instances[i].blas);
            if (!blas || !blas->deviceAddress || blas->device != device_)
                return false;
            VkAccelerationStructureInstanceKHR entry{};
            entry.transform = ToVkTransform(instances[i].worldTransform);
            entry.instanceCustomIndex = instances[i].instanceCustomIndex & 0x00FFFFFFu;
            entry.mask = instances[i].mask;
            entry.instanceShaderBindingTableRecordOffset = 0;
            entry.flags = instances[i].forceOpaque ? VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR : 0;
            entry.accelerationStructureReference = blas->deviceAddress;
            dst[i] = entry;
        }

        VkAccelerationStructureGeometryKHR geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        geometry.geometry.instances.arrayOfPointers = VK_FALSE;
        geometry.geometry.instances.data.deviceAddress = GetBufferDeviceAddress(tlas->instanceBuffer->buffer);

        VkAccelerationStructureBuildGeometryInfoKHR buildInfo{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        buildInfo.dstAccelerationStructure = tlas->handle;
        buildInfo.geometryCount = 1;
        buildInfo.pGeometries = &geometry;
        buildInfo.scratchData.deviceAddress = AlignScratchAddress(tlas->scratch->buffer);

        VkAccelerationStructureBuildRangeInfoKHR range{};
        range.primitiveCount = instanceCount;
        const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;

        const auto record = [&](VkCommandBuffer command) {
            VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            pre.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            pre.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(command,
                VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                0, 1, &pre, 0, nullptr, 0, nullptr);

            rtFn_.vkCmdBuildAccelerationStructuresKHR(command, 1, &buildInfo, &pRange);

            VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            post.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            post.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                0, 1, &post, 0, nullptr, 0, nullptr);
        };

        if (recordInFrame)
        {
            BeginFrame();
            EndOutputPass();
            record(frame_);
        }
        else
        {
            if (recording_)
            {
                EndOutputPass();
                Submit();
            }
            Upload(record);
        }
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan UpdateRayTracingTLAS: %s", e.what());
        return false;
    }
}

} // namespace VulkanDetail
} // namespace Aurora

#endif // GA_VULKAN_RAY_TRACING
