#include "vulkan/VulkanShaderAssets.h"
#include "vulkan/VulkanShaderReflection.h"
#include "Resource/FileSystem.h"
#include "Shader/ShaderManifest.h"
#include "spirv_reflect.h"

#include <stdexcept>
#include <string_view>

namespace Aurora
{
namespace
{

ShaderScope ScopeOf(std::string_view name)
{
    if (name == "ViewParams" || name.find("ViewParams_") == 0)
        return ShaderScope::View;
    if (name == "MaterialParams")
        return ShaderScope::Material;
    if (name == "DrawParams")
        return ShaderScope::Draw;
    throw std::runtime_error("unsupported SPIR-V constant block '" + std::string(name) + "'");
}

ShaderValueType TypeOf(const SpvReflectBlockVariable& variable)
{
    const auto flags = variable.type_description->type_flags;
    const auto& traits = variable.numeric;
    if ((flags & (SPV_REFLECT_TYPE_FLAG_ARRAY | SPV_REFLECT_TYPE_FLAG_STRUCT)) ||
        !(flags & SPV_REFLECT_TYPE_FLAG_FLOAT) || traits.scalar.width != 32)
        throw std::runtime_error("unsupported SPIR-V uniform field type");
    if (flags & SPV_REFLECT_TYPE_FLAG_MATRIX)
    {
        if (traits.matrix.row_count == 4 && traits.matrix.column_count == 4 && traits.matrix.stride == 16)
            return ShaderValueType::Matrix4x4;
        throw std::runtime_error("unsupported SPIR-V matrix layout");
    }
    switch (traits.vector.component_count)
    {
    case 0: case 1: return ShaderValueType::Float;
    case 2: return ShaderValueType::Float2;
    case 3: return ShaderValueType::Float3;
    case 4: return ShaderValueType::Float4;
    default: throw std::runtime_error("unsupported SPIR-V vector layout");
    }
}

void AppendBuffer(const SpvReflectDescriptorBinding& descriptor, uint32_t slot, ShaderStageBinary& layout)
{
    const auto& block = descriptor.block;
    ShaderBuffer buffer{ScopeOf(descriptor.name ? descriptor.name : ""), slot, block.padded_size, {}};
    for (uint32_t i = 0; i < block.member_count; ++i)
    {
        const auto& field = block.members[i];
        if (field.flags & SPV_REFLECT_VARIABLE_FLAGS_UNUSED)
            continue;
        const auto type = TypeOf(field);
        if (!field.name || field.offset > buffer.size ||
            ShaderFloatCount(type) * sizeof(float) > buffer.size - field.offset)
            throw std::runtime_error("invalid SPIR-V uniform field");
        // DXC represents HLSL matrices as transposed SPIR-V matrices.
        const bool hlslRowMajor = (field.decoration_flags & SPV_REFLECT_DECORATION_COLUMN_MAJOR) != 0;
        buffer.fields.push_back({field.name, field.offset, type, hlslRowMajor});
    }
    layout.buffers.push_back(std::move(buffer));
}

} // namespace

VulkanShaderReflection ReflectVulkanShader(const void* bytes, size_t size, ShaderStage stage, ShaderStageBinary* layout)
{
    SpvReflectShaderModule module{};
    if (spvReflectCreateShaderModule(size, bytes, &module) != SPV_REFLECT_RESULT_SUCCESS)
        throw std::runtime_error("cannot reflect SPIR-V module");
    struct ReleaseModule
    {
        SpvReflectShaderModule& module;
        ~ReleaseModule() { spvReflectDestroyShaderModule(&module); }
    } release{module};
    const bool compute = stage == ShaderStage::Compute;
    const auto expected = compute ? SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT :
        (stage == ShaderStage::Vertex ? SPV_REFLECT_SHADER_STAGE_VERTEX_BIT : SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT);
    if (module.shader_stage != expected || module.entry_point_count != 1)
        throw std::runtime_error("unexpected SPIR-V entry point or stage");

    VulkanShaderReflection reflection;
    reflection.entry = module.entry_point_name;
    const uint32_t stageBase = stage == ShaderStage::Pixel ? 256 : 0;
    for (uint32_t i = 0; i < module.descriptor_binding_count; ++i)
    {
        const auto& resource = module.descriptor_bindings[i];
        const auto type = static_cast<VkDescriptorType>(resource.descriptor_type);
        uint32_t begin = stageBase;
        uint32_t slots = 32;
        const bool writable = compute && type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && resource.binding >= 160;
        if (compute && type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
        {
            begin = writable ? 160 : 32;
            slots = writable ? 32 : 128;
        }
        else if (!compute && type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
        {
            begin += 32;
            slots = 128;
            if (resource.image.dim != SpvDim2D || resource.image.arrayed || resource.image.ms)
                throw std::runtime_error("expected a single-sample 2D texture");
        }
        else if (!compute && type == VK_DESCRIPTOR_TYPE_SAMPLER)
        {
            begin += 160;
            slots = 16;
        }
        else if (type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            throw std::runtime_error("unsupported SPIR-V descriptor type");
        if (resource.set != 0 || resource.count != 1 || resource.binding < begin ||
            resource.binding - begin >= slots || !resource.name)
            throw std::runtime_error("invalid SPIR-V descriptor mapping");

        const auto slot = resource.binding - begin;
        reflection.bindings.push_back({resource.binding, slot, type, writable});
        if (layout && !compute && type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            AppendBuffer(resource, slot, *layout);
        else if (layout && type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
        {
            auto kind = type == VK_DESCRIPTOR_TYPE_SAMPLER ? ShaderResourceKind::Sampler : ShaderResourceKind::Texture;
            if (type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
            {
                const auto* typeName = resource.type_description ? resource.type_description->type_name : nullptr;
                const std::string_view name = typeName ? typeName : "";
                const bool raw = resource.user_type == SPV_REFLECT_USER_TYPE_BYTE_ADDRESS_BUFFER ||
                    resource.user_type == SPV_REFLECT_USER_TYPE_RW_BYTE_ADDRESS_BUFFER ||
                    name == "type.ByteAddressBuffer" || name == "type.RWByteAddressBuffer";
                kind = writable ? (raw ? ShaderResourceKind::RWByteAddressBuffer : ShaderResourceKind::RWStructuredBuffer) :
                    (raw ? ShaderResourceKind::ByteAddressBuffer : ShaderResourceKind::StructuredBuffer);
            }
            layout->resources.push_back({resource.name, kind, slot});
        }
    }
    if (stage == ShaderStage::Vertex)
    {
        constexpr std::string_view namePrefix = "in.var.";
        for (uint32_t i = 0; i < module.input_variable_count; ++i)
        {
            const auto& input = *module.input_variables[i];
            if (input.decoration_flags & SPV_REFLECT_DECORATION_BUILT_IN)
                continue;
            const std::string_view name = input.name ? input.name : "";
            if (name.substr(0, namePrefix.size()) != namePrefix)
                throw std::runtime_error("missing DXC vertex semantic in SPIR-V");
            reflection.inputs.push_back({std::string(name.substr(namePrefix.size())), input.location});
        }
    }
    return reflection;
}

bool VulkanShaderAssets::Contains(const std::string& id) const
{
    std::error_code error;
    return IsShaderAssetId(id) && std::filesystem::is_regular_file(root_ / (id + ".shader"), error);
}

std::shared_ptr<const ShaderAsset> VulkanShaderAssets::Load(const std::string& id, std::string& error)
{
    try
    {
        if (!IsShaderAssetId(id))
            throw std::runtime_error("invalid shader ID");
        const auto manifest = ReadShaderManifest(root_ / (id + ".shader"));
        if (manifest.id != id)
            throw std::runtime_error("shader ID does not match the manifest");
        auto asset = std::make_shared<ShaderAsset>();
        asset->id = id;
        asset->pass = manifest.pass;
        asset->materialDefaults = manifest.defaults;
        const auto load = [&](ShaderStageBinary& binary, ShaderStage stage, const char* suffix,
                              const ShaderStageSource& source) {
            binary.bytecode = FileSystem::ReadLocalBytes(root_ / (id + suffix), 16 * 1024 * 1024);
            if (ReflectVulkanShader(binary.bytecode.data(), binary.bytecode.size(), stage, &binary).entry != source.entry)
                throw std::runtime_error("SPIR-V entry point does not match the shader manifest");
        };
        if (manifest.pass == ComputePass && manifest.compute)
            load(asset->compute, ShaderStage::Compute, ".cs.spv", *manifest.compute);
        else if (manifest.pass == "Forward" && manifest.vertex && manifest.pixel)
        {
            load(asset->vertex, ShaderStage::Vertex, ".vs.spv", *manifest.vertex);
            load(asset->pixel, ShaderStage::Pixel, ".ps.spv", *manifest.pixel);
        }
        else
            throw std::runtime_error("expected a Forward or Compute shader");
        error.clear();
        return asset;
    }
    catch (const std::exception& failure)
    {
        error = id + " (Vulkan): " + failure.what();
        return {};
    }
}

} // namespace Aurora
