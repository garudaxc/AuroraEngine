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

// The build assigns 0..255 to VS and 256..511 to PS, independently of D3D register numbers.
VulkanShaderReflection ReflectVulkanShader(const void* bytes, size_t size, ShaderStage stage,
    ShaderStageBinary* layout = nullptr);

} // namespace Aurora
