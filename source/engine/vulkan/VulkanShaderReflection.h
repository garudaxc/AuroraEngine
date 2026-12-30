#pragma once

#include "Render/RHI/RenderState.h"
#include "Resource/Texture.h"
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
    Texture::Type textureType = Texture::TP_2D;
};

struct VulkanShaderInput
{
    std::string semantic;
    uint32_t location;
};

struct VulkanShaderInterface
{
    uint32_t location;
    std::string semantic;
    uint32_t typeFlags;
    uint32_t componentCount;
};

struct VulkanShaderReflection
{
    std::string entry;
    std::vector<VulkanShaderBinding> bindings;
    std::vector<VulkanShaderInput> inputs;
    std::vector<VulkanShaderInterface> stageOutputs;
    std::vector<VulkanShaderInterface> stageInputs;
};

// Graphics assigns 0..255 to VS and 256..511 to PS. Compute uses a separate
// pipeline, with b registers at 0, t registers at 32 and u registers at 160, s registers at 192.
VulkanShaderReflection ReflectVulkanShader(const void* bytes, size_t size, ShaderStage stage,
    ShaderStageBinary* layout = nullptr);

} // namespace Aurora
