#pragma once

#include "Render/RenderState.h"
#include "Shader/ShaderAsset.h"

#include <vulkan/vulkan.h>

namespace Aurora
{

struct VulkanShaderBinding
{
    uint32_t binding;
    uint32_t slot;
    VkDescriptorType type;
    bool writable = false;
};

struct VulkanShaderInput
{
    std::string semantic;
    uint32_t location;
};

struct VulkanShaderReflection
{
    std::string entry;
    std::vector<VulkanShaderBinding> bindings;
    std::vector<VulkanShaderInput> inputs;
};

// Graphics assigns 0..255 to VS and 256..511 to PS. Compute uses a separate
// pipeline, with b registers at 0, t registers at 32 and u registers at 160.
VulkanShaderReflection ReflectVulkanShader(const void* bytes, size_t size, ShaderStage stage,
    ShaderStageBinary* layout = nullptr);

} // namespace Aurora
