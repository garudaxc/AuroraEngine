#include "vulkan/VulkanInternal.h"
#include "Core/StartupProfiler.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/RHI/RhiDebug.h"

namespace Aurora
{
namespace VulkanDetail
{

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
    auto result = std::make_unique<Pipeline>(device_, shader);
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
    {
        GA_STARTUP_SCOPE("vulkan.create_pipeline", "rhi");
        Check(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &result->handle),
            "vkCreateComputePipelines");
    }
    return *computePipelines_.emplace(shader.serial, std::move(result)).first->second;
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
                {
                    const VkImageView mip0View = !step.output->mipViews.empty()
                        ? step.output->mipViews[0] : step.output->view;
                    image = {VK_NULL_HANDLE, mip0View, VK_IMAGE_LAYOUT_GENERAL};
                }
                else if (binding.type == VK_DESCRIPTOR_TYPE_SAMPLER && binding.slot == 0)
                    image.sampler = GetSampler(pass.sampler);
                else if (binding.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && binding.slot < 3 && binding.textureType == Texture::TP_2D)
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
                BeginLabel(command, "TextureGen");
                NameImage(*step.output, "TextureGen", "Output", static_cast<uint32>(i));
                TransitionTargetMip(command, *step.output, 0, VK_IMAGE_LAYOUT_GENERAL);
                vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, step.pipeline->handle);
                vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, step.pipeline->layout,
                    0, 1, &step.set, 0, nullptr);
                vkCmdDispatch(command, passes[i].groupsX, passes[i].groupsY, 1);
                TransitionTargetMip(command, *step.output, 0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                EndLabel(command);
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

bool RenderDeviceVulkan::DispatchCompute(const ComputeDispatchDesc& desc)
{
    const auto* shader = dynamic_cast<const ShaderVulkan*>(desc.shader);
    bool blocked = !outputStack_.empty();
    if (blocked && !activeFramebuffer_ && desc.CanRunBetweenPasses(output_.color, output_.depth))
        blocked = false;
    // An outer logical pass (e.g. FXAA) can remain on the stack between
    // physical passes. A texture dispatch does not modify its saved output.
    if (IsMobileRender() && !activeFramebuffer_ && desc.recordInFrame && desc.uavTextureCount && !desc.uavBufferCount)
        blocked = false;
    if (!supportsCompute_ || failed_ || blocked || !shader || shader->device != device_ ||
        shader->stage != ShaderStage::Compute || !desc.groupCountX || !desc.groupCountY || !desc.groupCountZ ||
        desc.groupCountX > maxComputeGroups_[0] || desc.groupCountY > maxComputeGroups_[1] ||
        desc.groupCountZ > maxComputeGroups_[2])
        return false;
    try
    {
        auto findBufferSlot = [](const ComputeBufferBinding* items, uint32 count, uint32 slot) -> const GPUBuffer* {
            if (!items) return nullptr;
            for (uint32 i = 0; i < count; ++i)
                if (items[i].slot == slot)
                    return items[i].buffer;
            return nullptr;
        };
        auto findRwBufferSlot = [](const ComputeRWBufferBinding* items, uint32 count, uint32 slot) -> GPUBuffer* {
            if (!items) return nullptr;
            for (uint32 i = 0; i < count; ++i)
                if (items[i].slot == slot)
                    return items[i].buffer;
            return nullptr;
        };
        auto findSrvTextureSlot = [](const ComputeTextureBinding* items, uint32 count, uint32 slot) -> const ComputeTextureBinding* {
            if (!items) return nullptr;
            for (uint32 i = 0; i < count; ++i)
                if (items[i].slot == slot)
                    return &items[i];
            return nullptr;
        };
        auto findUavTextureSlot = [](const ComputeRWTextureBinding* items, uint32 count, uint32 slot) -> const ComputeRWTextureBinding* {
            if (!items) return nullptr;
            for (uint32 i = 0; i < count; ++i)
                if (items[i].slot == slot)
                    return &items[i];
            return nullptr;
        };
        auto findSamplerSlot = [](const ComputeSamplerBinding* items, uint32 count, uint32 slot) -> const ComputeSamplerBinding* {
            if (!items) return nullptr;
            for (uint32 i = 0; i < count; ++i)
                if (items[i].slot == slot)
                    return &items[i];
            return nullptr;
        };
#if GA_VULKAN_RAY_TRACING
        auto findTlasSlot = [](const ComputeTlasBinding* items, uint32 count, uint32 slot) -> const RayTracingTLAS* {
            if (!items) return nullptr;
            for (uint32 i = 0; i < count; ++i)
                if (items[i].slot == slot)
                    return items[i].tlas;
            return nullptr;
        };
#endif

        struct ImageTransitionReq
        {
            ImageStorage* img = nullptr;
            uint32 mipLevel = TextureView::kAllMips;
        };
        struct ResolvedBinding
        {
            uint32 dstBinding = 0;
            VkDescriptorType type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
            const BufferVulkan* buffer = nullptr;
            VkImageView imageView = VK_NULL_HANDLE;
            VkImageLayout imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            SamplerDesc sampler{};
#if GA_VULKAN_RAY_TRACING
            VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
#endif
        };

        const size_t bindingCount = shader->reflection.bindings.size();
        std::vector<ResolvedBinding> resolved;
        resolved.reserve(bindingCount);
        std::vector<ImageTransitionReq> srvImagesToTransition;
        std::vector<ImageTransitionReq> uavImagesToTransition;
        std::vector<std::shared_ptr<ImageStorage>> keepAliveImages;
        std::vector<VkBuffer> srvBufferHandles;
        std::vector<VkBuffer> uavBufferHandles;

        // Pre-validate all bindings and aliasing conflicts before mutating frame/command state.
        for (const auto& binding : shader->reflection.bindings)
        {
            ResolvedBinding item{};
            item.dstBinding = binding.binding;
            item.type = binding.type;
            if (binding.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            {
                const GPUBuffer* buffer = findBufferSlot(desc.constantBuffers, desc.constantCount, binding.slot);
                const auto* native = dynamic_cast<const BufferVulkan*>(buffer);
                if (!native || native->uniformBytes.empty() || native->uniformBytes.size() > maxUniformRange_)
                    return false;
                item.buffer = native;
            }
            else if (binding.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
            {
                const GPUBuffer* buffer = binding.writable
                    ? static_cast<const GPUBuffer*>(findRwBufferSlot(desc.uavBuffers, desc.uavBufferCount, binding.slot))
                    : findBufferSlot(desc.srvBuffers, desc.srvBufferCount, binding.slot);
                const auto* native = dynamic_cast<const BufferVulkan*>(buffer);
                const auto flag = binding.writable ? GPU_BUFFER_BIND_UNORDERED_ACCESS : GPU_BUFFER_BIND_SHADER_RESOURCE;
                if (!native || !native->storage || native->storage->device != device_ || !(native->GetDesc().bindFlags & flag))
                    return false;
                if (binding.writable)
                {
                    if (std::find(uavBufferHandles.begin(), uavBufferHandles.end(), native->storage->buffer) != uavBufferHandles.end())
                        return false;
                    uavBufferHandles.push_back(native->storage->buffer);
                }
                else
                {
                    srvBufferHandles.push_back(native->storage->buffer);
                }
                item.buffer = native;
            }
            else if (binding.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
            {
                const auto* entry = findSrvTextureSlot(desc.srvTextures, desc.srvTextureCount, binding.slot);
                const Texture* tex = entry ? entry->view.texture : nullptr;
                const uint32 mip = entry ? entry->view.mipLevel : TextureView::kAllMips;
                std::shared_ptr<ImageStorage> imgHolder;
                if (const auto* uploaded = dynamic_cast<const TextureVulkan*>(tex))
                    imgHolder = uploaded->storage;
                else if (const auto* rt = dynamic_cast<const RenderTargetVulkan*>(tex))
                    imgHolder = rt->storage;
                if (!imgHolder || imgHolder->device != device_ || !(imgHolder->usage & VK_IMAGE_USAGE_SAMPLED_BIT))
                    return false;
                VkImageView vkView = imgHolder->view;
                if (mip != TextureView::kAllMips)
                {
                    if (mip < imgHolder->mipViews.size())
                        vkView = imgHolder->mipViews[mip];
                    else if (mip == 0 && imgHolder->mipLevels == 1)
                        vkView = imgHolder->view;
                    else
                        return false;
                }
                srvImagesToTransition.push_back({imgHolder.get(), mip});
                keepAliveImages.push_back(std::move(imgHolder));
                item.imageView = vkView;
                item.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            else if (binding.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
            {
                const auto* entry = findUavTextureSlot(desc.uavTextures, desc.uavTextureCount, binding.slot);
                Texture* tex = entry ? entry->texture : nullptr;
                const uint32 mip = entry ? entry->mipLevel : 0u;
                const auto* native = dynamic_cast<const TextureVulkan*>(tex);
                if (!native || !native->storage || native->storage->device != device_ ||
                    !(native->storage->usage & VK_IMAGE_USAGE_STORAGE_BIT))
                    return false;
                const auto& imgHolder = native->storage;
                VkImageView vkView = VK_NULL_HANDLE;
                if (mip < imgHolder->mipViews.size())
                    vkView = imgHolder->mipViews[mip];
                else if (mip == 0 && imgHolder->mipLevels == 1)
                    vkView = imgHolder->view;
                else
                    return false;
                for (const auto& existingUav : uavImagesToTransition)
                {
                    if (existingUav.img == imgHolder.get() && existingUav.mipLevel == mip)
                        return false;
                }
                uavImagesToTransition.push_back({imgHolder.get(), mip});
                keepAliveImages.push_back(imgHolder);
                item.imageView = vkView;
                item.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            }
            else if (binding.type == VK_DESCRIPTOR_TYPE_SAMPLER)
            {
                const auto* entry = findSamplerSlot(desc.samplers, desc.samplerCount, binding.slot);
                item.sampler = entry ? entry->sampler : SamplerDesc{};
            }
#if GA_VULKAN_RAY_TRACING
            else if (binding.type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR)
            {
                if (!supportsRayTracing_)
                    return false;
                const RayTracingTLAS* tlas = findTlasSlot(desc.tlasBindings, desc.tlasCount, binding.slot);
                const auto* native = dynamic_cast<const TLASVulkan*>(tlas);
                if (!native || !native->handle || native->device != device_)
                    return false;
                item.tlas = native->handle;
            }
#endif
            else
            {
                return false;
            }
            resolved.push_back(item);
        }

        // Guard against SRV/UAV aliasing on both buffers and images in a single dispatch.
        for (VkBuffer sb : srvBufferHandles)
        {
            if (std::find(uavBufferHandles.begin(), uavBufferHandles.end(), sb) != uavBufferHandles.end())
                return false;
        }
        for (const auto& s : srvImagesToTransition)
        {
            for (const auto& u : uavImagesToTransition)
            {
                if (s.img == u.img && (s.mipLevel == TextureView::kAllMips || s.mipLevel == u.mipLevel))
                    return false;
            }
        }

        if (desc.recordInFrame)
        {
            BeginFrame();
            EndOutputPass();
            for (const auto& holder : keepAliveImages)
            {
                if (std::find(sampledTargets_.begin(), sampledTargets_.end(), holder) == sampledTargets_.end())
                    sampledTargets_.push_back(holder);
            }
        }
        else if (recording_)
        {
            EndOutputPass();
            Submit();
        }
        const auto& pipeline = PrepareComputePipeline(*shader);
        if (!desc.recordInFrame && !computePool_)
        {
            std::vector<VkDescriptorPoolSize> sizes{
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32},
                {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 160},
                {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64},
                {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 32},
                {VK_DESCRIPTOR_TYPE_SAMPLER, 16},
            };
#if GA_VULKAN_RAY_TRACING
            if (supportsRayTracing_)
                sizes.push_back({VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 16});
#endif
            VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pool.maxSets = 1;
            pool.poolSizeCount = static_cast<uint32>(sizes.size());
            pool.pPoolSizes = sizes.data();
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
        std::vector<VkDescriptorImageInfo> images;
        std::vector<VkWriteDescriptorSet> writes;
#if GA_VULKAN_RAY_TRACING
        std::vector<VkAccelerationStructureKHR> asHandles;
        std::vector<VkWriteDescriptorSetAccelerationStructureKHR> asWrites;
        asHandles.reserve(bindingCount);
        asWrites.reserve(bindingCount);
#endif
        buffers.reserve(bindingCount);
        images.reserve(bindingCount);
        writes.reserve(bindingCount);

        for (const auto& item : resolved)
        {
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = set;
            write.dstBinding = item.dstBinding;
            write.descriptorCount = 1;
            write.descriptorType = item.type;

            if (item.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            {
                const auto* native = item.buffer;
                if (desc.recordInFrame)
                    buffers.push_back(Snapshot(*native));
                else
                {
                    if (uniformIndex >= computeUniforms_.size())
                        computeUniforms_.push_back(AllocateBuffer((std::max)(VkDeviceSize{256},
                            static_cast<VkDeviceSize>(native->uniformBytes.size())),
                            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostMemory));
                    auto& uniform = computeUniforms_[uniformIndex];
                    if (uniform->size < native->uniformBytes.size())
                        uniform = AllocateBuffer(native->uniformBytes.size(), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostMemory);
                    std::memcpy(uniform->mapped, native->uniformBytes.data(), native->uniformBytes.size());
                    buffers.push_back({uniform->buffer, 0, native->uniformBytes.size()});
                    ++uniformIndex;
                }
                write.pBufferInfo = &buffers.back();
            }
            else if (item.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
            {
                const auto* native = item.buffer;
                buffers.push_back({native->storage->buffer, 0, native->GetDesc().byteSize});
                write.pBufferInfo = &buffers.back();
            }
            else if (item.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || item.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
            {
                images.push_back({VK_NULL_HANDLE, item.imageView, item.imageLayout});
                write.pImageInfo = &images.back();
            }
            else if (item.type == VK_DESCRIPTOR_TYPE_SAMPLER)
            {
                images.push_back({GetSampler(item.sampler), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED});
                write.pImageInfo = &images.back();
            }
#if GA_VULKAN_RAY_TRACING
            else if (item.type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR)
            {
                asHandles.push_back(item.tlas);
                VkWriteDescriptorSetAccelerationStructureKHR asWrite{
                    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
                asWrite.accelerationStructureCount = 1;
                asWrite.pAccelerationStructures = &asHandles.back();
                asWrites.push_back(asWrite);
                write.pNext = &asWrites.back();
            }
#endif
            writes.push_back(write);
        }

        vkUpdateDescriptorSets(device_, static_cast<uint32>(writes.size()), writes.data(), 0, nullptr);
        const auto record = [&](VkCommandBuffer command) {
            if (desc.recordInFrame)
            {
                VkMemoryBarrier reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                reuse.srcAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
                reuse.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                vkCmdPipelineBarrier(command,
                    VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &reuse, 0, nullptr, 0, nullptr);
            }
            for (const auto& req : srvImagesToTransition)
            {
                if (req.mipLevel == TextureView::kAllMips)
                    TransitionTarget(command, *req.img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                else
                    TransitionTargetMip(command, *req.img, req.mipLevel, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            const auto* name = desc.debugName && *desc.debugName ? desc.debugName : "Compute";
            uint32 targetIndex = 0;
            for (const auto& req : uavImagesToTransition)
            {
                NameImage(*req.img, name, "Output", targetIndex++);
                TransitionTargetMip(command, *req.img, req.mipLevel, VK_IMAGE_LAYOUT_GENERAL);
            }

            if (desc.recordInFrame && captureCount_) CaptureBoundary("Barrier");
            BeginLabel(command, name);
            vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.handle);
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.layout, 0, 1, &set, 0, nullptr);
            vkCmdDispatch(command, desc.groupCountX, desc.groupCountY, desc.groupCountZ);
            EndLabel(command);
            if (desc.recordInFrame && captureCount_)
                CaptureBoundary(desc.debugName && *desc.debugName ? desc.debugName : "Compute");

            for (const auto& req : uavImagesToTransition)
            {
                if (req.img->usage & VK_IMAGE_USAGE_SAMPLED_BIT)
                    TransitionTargetMip(command, *req.img, req.mipLevel, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }

            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT |
                VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                0, 1, &barrier, 0, nullptr, 0, nullptr);
        };
        if (desc.recordInFrame)
        {
            record(frame_);
            if (IsMobileRender())
                for (uint32 i = 0; i < desc.uavBufferCount; ++i)
                    if (auto* target = dynamic_cast<BufferVulkan*>(desc.uavBuffers[i].buffer))
                        target->lastComputeWrite = recordingSerial_;
        }
        else
            Upload(record, desc.debugName && *desc.debugName ? desc.debugName : "Compute");
        Profiler::Get().RecordComputeDispatch();
        RhiDebugTracker::Get().OnDispatchCompute(desc);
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
    auto result = std::make_unique<Pipeline>(device_, vertex, pixel_);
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

    const VkVertexInputBindingDescription streams[2]{
        {0, result->input.stride,
            perInstance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX},
        {1, result->input.instanceStride, VK_VERTEX_INPUT_RATE_INSTANCE},
    };
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = (!perInstance && result->input.hasInstanceStream) ? 2u : 1u;
    input.pVertexBindingDescriptions = streams;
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
    {
        GA_STARTUP_SCOPE("vulkan.create_pipeline", "rhi");
        Check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &result->handle),
            "vkCreateGraphicsPipelines");
    }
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
            std::vector<VkDescriptorPoolSize> sizes{
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1536},
                {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2048},
                {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 256},
                {VK_DESCRIPTOR_TYPE_SAMPLER, 512},
                {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048},
            };
#if GA_VULKAN_RAY_TRACING
            if (supportsRayTracing_)
                sizes.push_back({VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 64});
#endif
            VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pool.maxSets = 256;
            pool.poolSizeCount = static_cast<uint32>(sizes.size());
            pool.pPoolSizes = sizes.data();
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
                const Texture* fallback = fallbackTexture_.get();
                if (resource.textureType == Texture::TP_CUBE)
                    fallback = fallbackCubeTexture_.get();
                else if (resource.textureType == Texture::TP_2D_ARRAY)
                    fallback = fallbackTextureArray_.get();
                const auto* texture = found != bound.textures.end() && found->second ? found->second : fallback;
                if (texture->GetType() != resource.textureType)
                    throw std::runtime_error("Vulkan texture dimension mismatch");
                const ImageStorage* image = nullptr;
                if (const auto* uploaded = dynamic_cast<const TextureVulkan*>(texture);
                    uploaded && uploaded->storage &&
                    uploaded->storage->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                {
                    image = uploaded->storage.get();
                    if (image->device == device_ && std::find(sampledTargets_.begin(), sampledTargets_.end(),
                        uploaded->storage) == sampledTargets_.end())
                        sampledTargets_.push_back(uploaded->storage);
                }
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
    auto isDeviceOwnedBuffer = [&](const GPUBuffer* buf) {
        const auto* native = dynamic_cast<const BufferVulkan*>(buf);
        return native && native->storage && native->storage->device == device_;
    };
    const bool dualStreamInstanced = (op.GeometryBuffer != nullptr && op.InstanceBuffer != nullptr);
    const bool singleStreamInstanced = (op.GeometryBuffer == nullptr && op.InstanceBuffer != nullptr);
    if (dualStreamInstanced)
    {
        const auto instanceStride = op.mVertexFactory->GetInstanceStride();
        if (!geometry || !isDeviceOwnedBuffer(geometry->vertices.get()) ||
            (geometry->indices && !isDeviceOwnedBuffer(geometry->indices.get())) ||
            !instances || !instances->storage ||
            instances->storage->device != device_ ||
            !(instances->GetDesc().bindFlags & GPU_BUFFER_BIND_VERTEX) || !instanceStride ||
            uint64(op.FirstInstance) + op.InstanceCount > instances->GetDesc().byteSize / instanceStride ||
            op.BaseVertexIndex < 0)
            return false;
        if (geometry->indices)
        {
            if (op.StartIndex > geometry->indexCount ||
                static_cast<uint32>(op.IndexCount) > geometry->indexCount - op.StartIndex)
                return false;
        }
        else
        {
            if (static_cast<uint32>(op.BaseVertexIndex) > geometry->vertexCount ||
                static_cast<uint32>(op.IndexCount) > geometry->vertexCount - static_cast<uint32>(op.BaseVertexIndex))
                return false;
        }
        if (!op.InstanceCount)
            return true;
    }
    else if (singleStreamInstanced)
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
    else if (!geometry || !isDeviceOwnedBuffer(geometry->vertices.get()) ||
        (geometry->indices && !isDeviceOwnedBuffer(geometry->indices.get())))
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
        const auto& pipeline = PreparePipeline(*op.mVertexFactory, *vertex_, op.PrimType, singleStreamInstanced);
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
        if (dualStreamInstanced)
        {
            const VkBuffer buffers[2]{
                static_cast<const BufferVulkan&>(*geometry->vertices).storage->buffer,
                instances->storage->buffer,
            };
            const VkDeviceSize starts[2]{0, 0};
            vkCmdBindVertexBuffers(frame_, 0, 2, buffers, starts);
            if (geometry->indices)
            {
                const auto index = static_cast<const BufferVulkan&>(*geometry->indices).storage->buffer;
                vkCmdBindIndexBuffer(frame_, index, 0, geometry->indexType);
                vkCmdDrawIndexed(frame_, op.IndexCount, op.InstanceCount, op.StartIndex, op.BaseVertexIndex, op.FirstInstance);
                Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
                    static_cast<std::uint32_t>(op.IndexCount), op.InstanceCount, true, true);
            }
            else
            {
                vkCmdDraw(frame_, op.IndexCount, op.InstanceCount, static_cast<uint32>(op.BaseVertexIndex), op.FirstInstance);
                Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
                    static_cast<std::uint32_t>(op.IndexCount), op.InstanceCount, false, true);
            }
        }
        else if (singleStreamInstanced)
        {
            const auto vertex = instances->storage->buffer;
            const VkDeviceSize start = 0;
            vkCmdBindVertexBuffers(frame_, 0, 1, &vertex, &start);
            vkCmdDraw(frame_, op.IndexCount, op.InstanceCount, static_cast<uint32>(op.BaseVertexIndex), op.FirstInstance);
            Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
                static_cast<std::uint32_t>(op.IndexCount), op.InstanceCount, false, true);
        }
        else
        {
            const auto vertex = static_cast<const BufferVulkan&>(*geometry->vertices).storage->buffer;
            const VkDeviceSize start = 0;
            vkCmdBindVertexBuffers(frame_, 0, 1, &vertex, &start);
            if (geometry->indices)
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
        }
        RhiDebugTracker::Get().OnDraw(op);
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

bool RenderDeviceVulkan::ExecuteShaderDrawIndirect(const IndirectDrawDesc& drawDesc, const GPUShaderObject& shader)
{
    const auto& view = output_.viewport;
    if (failed_ || (!output_.color && !output_.depth) || !vertex_ || vertex_ != &shader ||
        vertex_->stage != ShaderStage::Vertex ||
        (output_.color && (!pixel_ || pixel_->stage != ShaderStage::Pixel)) ||
        (pixel_ && pixel_->stage != ShaderStage::Pixel) ||
        !drawDesc.vertexFactory || static_cast<uint8>(drawDesc.primType) > static_cast<uint8>(RenderOperator::PT_TRIANGLESTRIP) ||
        !view.extent.width || !view.extent.height)
        return false;

    const auto* geometry = dynamic_cast<const GeometryVulkan*>(drawDesc.geometryBuffer);
    const auto* indirect = dynamic_cast<const BufferVulkan*>(drawDesc.indirectArgsBuffer);
    const auto* instances = dynamic_cast<const BufferVulkan*>(drawDesc.instanceBuffer);
    auto isDeviceOwnedBuffer = [&](const GPUBuffer* buf) {
        const auto* native = dynamic_cast<const BufferVulkan*>(buf);
        return native && native->storage && native->storage->device == device_;
    };
    if (!geometry || !isDeviceOwnedBuffer(geometry->vertices.get()) ||
        !isDeviceOwnedBuffer(geometry->indices.get()) ||
        !indirect || !indirect->storage || indirect->storage->device != device_ ||
        !(indirect->GetDesc().bindFlags & GPU_BUFFER_BIND_INDIRECT_ARGS) ||
        (drawDesc.indirectArgsOffset % 4u) != 0u ||
        uint64(drawDesc.indirectArgsOffset) + sizeof(DrawIndexedIndirectArgs) > indirect->GetDesc().byteSize)
        return false;

    bool factoryHasInstanceStream = false;
    for (const auto& item : drawDesc.vertexFactory->mVertexLayouts)
    {
        if (item.inputSlot == 1 || item.instanceStepRate > 0)
        {
            factoryHasInstanceStream = true;
            break;
        }
    }
    if (factoryHasInstanceStream && !drawDesc.instanceBuffer)
        return false;

    if (drawDesc.instanceBuffer)
    {
        const auto instanceStride = drawDesc.vertexFactory->GetInstanceStride();
        if (!instances || !instances->storage || instances->storage->device != device_ ||
            !(instances->GetDesc().bindFlags & GPU_BUFFER_BIND_VERTEX) || !instanceStride ||
            (drawDesc.instanceBufferByteOffset % 4u) != 0u ||
            uint64(drawDesc.instanceBufferByteOffset) + instanceStride > instances->GetDesc().byteSize)
            return false;
    }

    try
    {
        BeginOutputPass();
        const auto& pipeline = PreparePipeline(*drawDesc.vertexFactory, *vertex_, drawDesc.primType, false);
        vkCmdBindPipeline(frame_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.handle);
        BindDrawDescriptors(pipeline);
        const VkViewport viewport{static_cast<float>(view.offset.x),
            static_cast<float>(view.offset.y) + view.extent.height,
            static_cast<float>(view.extent.width), -static_cast<float>(view.extent.height), 0.0f, 1.0f};
        vkCmdSetViewport(frame_, 0, 1, &viewport);
        const auto& targetDesc = output_.color ? output_.color->GetDesc() : output_.depth->GetDesc();
        const auto x = std::clamp<int64>(view.offset.x, 0, targetDesc.nWidth);
        const auto y = std::clamp<int64>(view.offset.y, 0, targetDesc.nHeight);
        const auto right = std::clamp<int64>(static_cast<int64>(view.offset.x) + view.extent.width, x, targetDesc.nWidth);
        const auto bottom = std::clamp<int64>(static_cast<int64>(view.offset.y) + view.extent.height, y, targetDesc.nHeight);
        const VkRect2D scissor{{static_cast<int32>(x), static_cast<int32>(y)},
            {static_cast<uint32>(right - x), static_cast<uint32>(bottom - y)}};
        vkCmdSetScissor(frame_, 0, 1, &scissor);
        vkCmdSetBlendConstants(frame_, output_.blendFactor.Ptr());

        if (instances)
        {
            const VkBuffer buffers[2]{
                static_cast<const BufferVulkan&>(*geometry->vertices).storage->buffer,
                instances->storage->buffer,
            };
            const VkDeviceSize starts[2]{0, drawDesc.instanceBufferByteOffset};
            vkCmdBindVertexBuffers(frame_, 0, 2, buffers, starts);
        }
        else
        {
            const VkBuffer vertex = static_cast<const BufferVulkan&>(*geometry->vertices).storage->buffer;
            const VkDeviceSize start = 0;
            vkCmdBindVertexBuffers(frame_, 0, 1, &vertex, &start);
        }
        const auto index = static_cast<const BufferVulkan&>(*geometry->indices).storage->buffer;
        vkCmdBindIndexBuffer(frame_, index, 0, geometry->indexType);
        vkCmdDrawIndexedIndirect(frame_, indirect->storage->buffer, drawDesc.indirectArgsOffset,
            1u, sizeof(DrawIndexedIndirectArgs));
        Profiler::Get().RecordIndirectDrawCall();
        RhiDebugTracker::Get().OnDrawIndirect(drawDesc);
        return true;
    }
    catch (const std::exception& e)
    {
        GLog->Error("Vulkan indirect draw: %s", e.what());
        return false;
    }
}

} // namespace VulkanDetail
} // namespace Aurora
