#include "vulkan/VulkanShaderAssets.h"
#include "vulkan/VulkanShaderReflection.h"
#include "Resource/FileSystem.h"
#if !defined(GA_VULKAN_LOOSE_ASSETS)
#include "Resource/PakFile.h"
#endif
#include "Shader/ShaderManifest.h"
#include "System/Platform.h"
#include "tinygltf/json.hpp"
#include "spirv_reflect.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace Aurora
{
namespace
{
using nlohmann::json;
namespace fs = std::filesystem;

constexpr char IndexName[] = "index.json";
constexpr int PackVersion = 2;
constexpr uint32_t MaxEntrySize = 16 * 1024 * 1024;

std::runtime_error Error(const std::string& message)
{
    return std::runtime_error(message);
}

ShaderScope ScopeOf(std::string_view name, bool compute)
{
    if (compute)
    {
        if (name == "ComputeParams")
            return ShaderScope::Draw;
        throw Error("unsupported compute SPIR-V constant block '" + std::string(name) + "'");
    }
    if (name == "ViewParams" || name.find("ViewParams_") == 0)
        return ShaderScope::View;
    if (name == "MaterialParams")
        return ShaderScope::Material;
    if (name == "DrawParams")
        return ShaderScope::Draw;
    throw Error("unsupported SPIR-V constant block '" + std::string(name) + "'");
}

ShaderValueType TypeOf(const SpvReflectBlockVariable& variable)
{
    const auto flags = variable.type_description->type_flags;
    const auto& traits = variable.numeric;
    if ((flags & (SPV_REFLECT_TYPE_FLAG_ARRAY | SPV_REFLECT_TYPE_FLAG_STRUCT)) ||
        !(flags & SPV_REFLECT_TYPE_FLAG_FLOAT) || traits.scalar.width != 32)
        throw Error("unsupported SPIR-V uniform field type");
    if (flags & SPV_REFLECT_TYPE_FLAG_MATRIX)
    {
        if (traits.matrix.row_count == 4 && traits.matrix.column_count == 4 && traits.matrix.stride == 16)
            return ShaderValueType::Matrix4x4;
        throw Error("unsupported SPIR-V matrix layout");
    }
    switch (traits.vector.component_count)
    {
    case 0: case 1: return ShaderValueType::Float;
    case 2: return ShaderValueType::Float2;
    case 3: return ShaderValueType::Float3;
    case 4: return ShaderValueType::Float4;
    default: throw Error("unsupported SPIR-V vector layout");
    }
}

ShaderValueType ConstantType(uint32_t width)
{
    switch (width)
    {
    case 1: return ShaderValueType::Float;
    case 2: return ShaderValueType::Float2;
    case 3: return ShaderValueType::Float3;
    case 4: return ShaderValueType::Float4;
    case 16: return ShaderValueType::Matrix4x4;
    default: throw Error("invalid Shader constant width");
    }
}

void AppendBuffer(const SpvReflectDescriptorBinding& descriptor, uint32_t slot,
    ShaderStageBinary& layout, bool compute)
{
    const auto& block = descriptor.block;
    const uint32_t alignedSize = (std::max)(16u, (block.padded_size + 15u) & ~15u);
    ShaderBuffer buffer{ScopeOf(descriptor.name ? descriptor.name : "", compute), slot, alignedSize, {}};
    for (uint32_t i = 0; i < block.member_count; ++i)
    {
        const auto& field = block.members[i];
        if (field.flags & SPV_REFLECT_VARIABLE_FLAGS_UNUSED)
            continue;
        const auto flags = field.type_description ? field.type_description->type_flags : 0u;
        const bool scalarOrVector =
            (flags & (SPV_REFLECT_TYPE_FLAG_ARRAY | SPV_REFLECT_TYPE_FLAG_STRUCT | SPV_REFLECT_TYPE_FLAG_MATRIX)) == 0;
        if (compute && (flags & SPV_REFLECT_TYPE_FLAG_INT) && scalarOrVector)
            continue;
        const auto type = TypeOf(field);
        if (!field.name || field.offset > buffer.size ||
            ShaderFloatCount(type) * sizeof(float) > buffer.size - field.offset)
            throw Error("invalid SPIR-V uniform field");
        // DXC represents HLSL matrices as transposed SPIR-V matrices.
        const bool hlslRowMajor = (field.decoration_flags & SPV_REFLECT_DECORATION_COLUMN_MAJOR) != 0;
        buffer.fields.push_back({field.name, field.offset, type, hlslRowMajor});
    }
    layout.buffers.push_back(std::move(buffer));
}

VulkanShaderInterface DescribeInterface(const SpvReflectInterfaceVariable& var, std::string_view prefix)
{
    std::string_view name = var.name ? var.name : "";
    if (name.substr(0, prefix.size()) == prefix)
        name.remove_prefix(prefix.size());
    const uint32_t typeFlags = var.type_description ?
        (var.type_description->type_flags & (SPV_REFLECT_TYPE_FLAG_FLOAT | SPV_REFLECT_TYPE_FLAG_INT)) : 0u;
    const uint32_t count = var.numeric.vector.component_count ? var.numeric.vector.component_count : 1u;
    return {var.location, std::string(name), typeFlags, count};
}

void ValidateStageLink(const VulkanShaderReflection& vertex, const VulkanShaderReflection& pixel)
{
    for (const auto& input : pixel.stageInputs)
    {
        const auto found = std::find_if(vertex.stageOutputs.begin(), vertex.stageOutputs.end(),
            [&](const VulkanShaderInterface& output) {
                return output.location == input.location;
            });
        if (found == vertex.stageOutputs.end() || found->semantic != input.semantic ||
            found->typeFlags != input.typeFlags || found->componentCount < input.componentCount)
            throw Error("VS/PS signature mismatch at " + input.semantic +
                " (location " + std::to_string(input.location) + ")");
    }
}

void ValidateLayout(const ShaderAsset& asset)
{
    ValidateShaderAssetIdentity(asset.id, asset.pass);
    const bool computeOnly = asset.pass == ComputePass;
    const bool pixelOptional = asset.pass == ShadowCasterPass;
    if (computeOnly)
    {
        if (asset.compute.bytecode.empty() || !asset.vertex.bytecode.empty() || !asset.pixel.bytecode.empty() ||
            !asset.materialDefaults.empty())
            throw Error("invalid Shader stages for Compute pass");
    }
    else if (asset.vertex.bytecode.empty() || (!pixelOptional && asset.pixel.bytecode.empty()) ||
        !asset.compute.bytecode.empty())
    {
        throw Error("invalid Shader stages for pass '" + asset.pass + "'");
    }
    std::map<std::pair<ShaderScope, std::string>, ShaderValueType> fields;
    std::map<std::string, ShaderResourceKind> resources;
    const std::array<const ShaderStageBinary*, 3> stages{&asset.vertex, &asset.pixel, &asset.compute};
    for (const auto* stage : stages)
    {
        const bool isComputeStage = stage == &asset.compute;
        std::array<bool, 14> buffers{};
        std::array<bool, 128> srvs{};
        std::array<bool, 8> uavs{};
        std::array<bool, 16> samplers{};
        for (const auto& buffer : stage->buffers)
        {
            if (static_cast<unsigned>(buffer.scope) > static_cast<unsigned>(ShaderScope::Draw) ||
                buffer.slot >= buffers.size() || buffers[buffer.slot] ||
                !buffer.size || buffer.size % 16 || buffer.size > 65536)
                throw Error("invalid constant buffer layout");
            buffers[buffer.slot] = true;
            for (const auto& field : buffer.fields)
            {
                const uint32_t bytes = ShaderFloatCount(field.type) * sizeof(float);
                if (field.name.empty() || !bytes ||
                    field.offset % 4 || field.offset > buffer.size || bytes > buffer.size - field.offset)
                    throw Error("invalid layout for parameter '" + field.name + "'");
                const auto inserted = fields.emplace(std::make_pair(buffer.scope, field.name), field.type);
                if (inserted.first->second != field.type)
                    throw Error("incompatible stages for parameter '" + field.name + "'");
            }
        }
        for (const auto& resource : stage->resources)
        {
            if (resource.name.empty())
                throw Error("resource name is missing");
            const bool isSrv = resource.kind == ShaderResourceKind::Texture ||
                resource.kind == ShaderResourceKind::TextureCube ||
                resource.kind == ShaderResourceKind::Texture2DArray ||
                (isComputeStage && (resource.kind == ShaderResourceKind::StructuredBuffer ||
                    resource.kind == ShaderResourceKind::ByteAddressBuffer ||
                    resource.kind == ShaderResourceKind::AccelerationStructure));
            const bool isUav = isComputeStage && (resource.kind == ShaderResourceKind::RWByteAddressBuffer ||
                resource.kind == ShaderResourceKind::RWStructuredBuffer || resource.kind == ShaderResourceKind::RWTexture2D);
            if (isSrv && resource.slot < srvs.size() && !srvs[resource.slot])
                srvs[resource.slot] = true;
            else if (isUav && resource.slot < uavs.size() && !uavs[resource.slot])
                uavs[resource.slot] = true;
            else if (resource.kind == ShaderResourceKind::Sampler && resource.slot < samplers.size() &&
                !samplers[resource.slot])
                samplers[resource.slot] = true;
            else
                throw Error("invalid slot for resource '" + resource.name + "'");
            const auto inserted = resources.emplace(resource.name, resource.kind);
            if (inserted.first->second != resource.kind)
                throw Error("incompatible stages for resource '" + resource.name + "'");
        }
    }
    for (const auto& item : asset.materialDefaults)
    {
        const auto it = fields.find({ShaderScope::Material, item.first});
        if (it == fields.end() || ShaderFloatCount(it->second) != item.second.size() ||
            !std::all_of(item.second.begin(), item.second.end(), [](float value) { return std::isfinite(value); }))
            throw Error("invalid default for material parameter '" + item.first + "'");
    }
}

json EncodeStage(const ShaderStageBinary& stage)
{
    json buffers = json::array(), resources = json::array();
    for (const auto& buffer : stage.buffers)
    {
        json fields = json::array();
        for (const auto& field : buffer.fields)
            fields.push_back({field.name, field.offset, ShaderFloatCount(field.type), field.rowMajor});
        buffers.push_back({static_cast<int>(buffer.scope), buffer.slot, buffer.size, std::move(fields)});
    }
    for (const auto& resource : stage.resources)
        resources.push_back({resource.name, static_cast<int>(resource.kind), resource.slot});
    return {{"buffers", std::move(buffers)}, {"resources", std::move(resources)}};
}

template<class T>
T ReadIndex(const json& value, uint32_t max)
{
    if (!value.is_number_unsigned() || value.get<uint64_t>() > max)
        throw Error("invalid number in Shader index");
    return static_cast<T>(value.get<uint32_t>());
}

ShaderStageBinary DecodeStage(const json& meta, std::vector<uint8_t> bytecode)
{
    if (bytecode.empty())
        throw Error("empty Shader bytecode in pack");
    ShaderStageBinary stage;
    stage.bytecode = std::move(bytecode);
    for (const auto& entry : meta.at("buffers"))
    {
        ShaderBuffer buffer{ReadIndex<ShaderScope>(entry.at(0), 2),
            ReadIndex<uint32_t>(entry.at(1), 13), ReadIndex<uint32_t>(entry.at(2), 65536), {}};
        for (const auto& field : entry.at(3))
            buffer.fields.push_back({field.at(0), ReadIndex<uint32_t>(field.at(1), 65536),
                ConstantType(ReadIndex<uint32_t>(field.at(2), 16)), field.at(3)});
        stage.buffers.push_back(std::move(buffer));
    }
    for (const auto& entry : meta.at("resources"))
        stage.resources.push_back({entry.at(0), ReadIndex<ShaderResourceKind>(entry.at(1),
            static_cast<uint32_t>(ShaderResourceKind::Texture2DArray)),
            ReadIndex<uint32_t>(entry.at(2), 127)});
    return stage;
}

} // namespace

VulkanShaderReflection ReflectVulkanShader(const void* bytes, size_t size, ShaderStage stage, ShaderStageBinary* layout)
{
    SpvReflectShaderModule module{};
    if (spvReflectCreateShaderModule(size, bytes, &module) != SPV_REFLECT_RESULT_SUCCESS)
        throw Error("cannot reflect SPIR-V module");
    struct ReleaseModule
    {
        SpvReflectShaderModule& module;
        ~ReleaseModule() { spvReflectDestroyShaderModule(&module); }
    } release{module};
    const bool compute = stage == ShaderStage::Compute;
    const auto expected = compute ? SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT :
        (stage == ShaderStage::Vertex ? SPV_REFLECT_SHADER_STAGE_VERTEX_BIT : SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT);
    if (module.shader_stage != expected || module.entry_point_count != 1)
        throw Error("unexpected SPIR-V entry point or stage");

    VulkanShaderReflection reflection;
    reflection.entry = module.entry_point_name;
    const uint32_t stageBase = stage == ShaderStage::Pixel ? 256 : 0;
    for (uint32_t i = 0; i < module.descriptor_binding_count; ++i)
    {
        const auto& resource = module.descriptor_bindings[i];
        const auto type = static_cast<VkDescriptorType>(resource.descriptor_type);
        uint32_t begin = stageBase;
        uint32_t slots = 32;
        const bool writable = compute && (type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
            (type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && resource.binding >= 160));
        Texture::Type textureType = Texture::TP_2D;
        if (compute && type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
        {
            begin = writable ? 160 : 32;
            slots = writable ? 32 : 128;
        }
        else if (compute && type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
        {
            begin = 160;
            if (resource.image.dim != SpvDim2D || resource.image.arrayed || resource.image.ms)
                throw Error("expected a single-sample 2D storage image");
        }
        else if (compute && type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR)
        {
            begin = 32;
            slots = 128;
        }
        else if (type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
        {
            begin += 32;
            slots = 128;
            if (resource.image.ms)
                throw Error("multisampled textures are unsupported");
            if (resource.image.dim == SpvDim2D && resource.image.arrayed)
                textureType = Texture::TP_2D_ARRAY;
            else if (resource.image.dim == SpvDim2D && !resource.image.arrayed)
                textureType = Texture::TP_2D;
            else if (resource.image.dim == SpvDimCube && !resource.image.arrayed)
                textureType = Texture::TP_CUBE;
            else
                throw Error("expected a single-sample 2D, 2DArray, or Cube texture");
        }
        else if (type == VK_DESCRIPTOR_TYPE_SAMPLER)
        {
            begin += compute ? 192 : 160;
            slots = 16;
        }
        else if (type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            throw Error("unsupported SPIR-V descriptor type");
        if (resource.set != 0 || resource.count != 1 || resource.binding < begin ||
            resource.binding - begin >= slots || !resource.name)
            throw Error("invalid SPIR-V descriptor mapping");

        const auto slot = resource.binding - begin;
        reflection.bindings.push_back({resource.binding, slot, type, writable, textureType});
        if (layout && type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            AppendBuffer(resource, slot, *layout, compute);
        else if (layout && type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
        {
            auto kind = type == VK_DESCRIPTOR_TYPE_SAMPLER ? ShaderResourceKind::Sampler :
                (textureType == Texture::TP_CUBE ? ShaderResourceKind::TextureCube :
                    (textureType == Texture::TP_2D_ARRAY ? ShaderResourceKind::Texture2DArray : ShaderResourceKind::Texture));
            if (type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
                kind = ShaderResourceKind::RWTexture2D;
            else if (type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR)
                kind = ShaderResourceKind::AccelerationStructure;
            else if (type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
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
        constexpr std::string_view inPrefix = "in.var.";
        for (uint32_t i = 0; i < module.input_variable_count; ++i)
        {
            const auto& input = *module.input_variables[i];
            if (input.decoration_flags & SPV_REFLECT_DECORATION_BUILT_IN)
                continue;
            const std::string_view name = input.name ? input.name : "";
            if (name.substr(0, inPrefix.size()) != inPrefix)
                throw Error("missing DXC vertex semantic in SPIR-V");
            reflection.inputs.push_back({std::string(name.substr(inPrefix.size())), input.location});
        }
        constexpr std::string_view outPrefix = "out.var.";
        for (uint32_t i = 0; i < module.output_variable_count; ++i)
        {
            const auto& output = *module.output_variables[i];
            if (output.decoration_flags & SPV_REFLECT_DECORATION_BUILT_IN)
                continue;
            reflection.stageOutputs.push_back(DescribeInterface(output, outPrefix));
        }
    }
    else if (stage == ShaderStage::Pixel)
    {
        constexpr std::string_view inPrefix = "in.var.";
        for (uint32_t i = 0; i < module.input_variable_count; ++i)
        {
            const auto& input = *module.input_variables[i];
            if (input.decoration_flags & SPV_REFLECT_DECORATION_BUILT_IN)
                continue;
            reflection.stageInputs.push_back(DescribeInterface(input, inPrefix));
        }
    }
    return reflection;
}

struct VulkanShaderAssets::Storage
{
    fs::path path;
    bool fromAssetFs = false;
    std::string assetRoot;
    std::map<std::string, ShaderManifest> manifest;
    json indexed;
#if !defined(GA_VULKAN_LOOSE_ASSETS)
    std::unique_ptr<PakReader> archive;
#endif
    std::map<std::string, std::shared_ptr<const ShaderAsset>> loaded;
};

VulkanShaderAssets::VulkanShaderAssets() = default;
VulkanShaderAssets::~VulkanShaderAssets() = default;

namespace
{
std::vector<uint8_t> ReadAssetBytes(const std::string& path, size_t maxBytes)
{
    if (GFileSys == nullptr)
        throw Error("GFileSys is null");
    FilePtr file(GFileSys->OpenFile(path, true));
    if (!file)
        throw Error("cannot open asset: " + path);
    const size_t size = file->Size();
    if (size == 0 || size > maxBytes || size > static_cast<size_t>((std::numeric_limits<int>::max)()))
        throw Error("invalid asset size: " + path);
    std::vector<uint8_t> bytes(size);
    if (!file->Read(bytes.data(), static_cast<int>(size)))
        throw Error("short asset read: " + path);
    return bytes;
}
} // namespace

bool VulkanShaderAssets::OpenDirectory(const fs::path& root, std::string& error)
{
    try
    {
        auto next = std::make_unique<Storage>();
        std::error_code ec;
        if (fs::exists(root, ec) && fs::is_directory(root, ec))
        {
            next->path = fs::canonical(root);
            for (const auto& entry : fs::recursive_directory_iterator(next->path))
            {
                if (!entry.is_regular_file() || entry.path().extension() != ".shader")
                    continue;
                auto manifest = ReadShaderManifest(entry.path());
                const auto id = manifest.id;
                if (!next->manifest.emplace(id, std::move(manifest)).second)
                    throw Error("duplicate Shader ID '" + id + "': " + entry.path().u8string());
            }
        }
        else if (GPlatform != nullptr && GFileSys != nullptr)
        {
            std::string assetRoot = root.u8string();
            std::replace(assetRoot.begin(), assetRoot.end(), '\\', '/');
            while (!assetRoot.empty() && assetRoot.back() == '/')
                assetRoot.pop_back();
            const Array<String> files = GPlatform->ListFile(assetRoot, "*.shader");
            for (const auto& name : files)
            {
                const std::string full = assetRoot.empty() ? name : (assetRoot + "/" + name);
                const auto bytes = ReadAssetBytes(full, MaxEntrySize);
                auto manifest = ParseShaderManifest(bytes, fs::u8path(full));
                const auto id = manifest.id;
                if (!next->manifest.emplace(id, std::move(manifest)).second)
                    throw Error("duplicate Shader ID '" + id + "': " + full);
            }
            next->fromAssetFs = true;
            next->assetRoot = std::move(assetRoot);
            next->path = fs::u8path(next->assetRoot);
        }
        if (next->manifest.empty())
            throw Error("no .shader manifests under " + root.u8string());
        storage_ = std::move(next);
        error.clear();
        return true;
    }
    catch (const std::exception& e)
    {
        error = root.u8string() + " (Vulkan): " + e.what();
        return false;
    }
}

bool VulkanShaderAssets::OpenPack(const fs::path& path, std::string& error)
{
#if defined(GA_VULKAN_LOOSE_ASSETS)
    (void)path;
    error = "This Vulkan build loads loose shader assets.";
    return false;
#else
    try
    {
        auto next = std::make_unique<Storage>();
        next->path = path;
        next->archive = std::make_unique<PakReader>(path);
        auto index = json::parse(next->archive->Read(IndexName, MaxEntrySize));
        if (index.at("version") != PackVersion || index.at("backend") != "vulkan")
            throw Error("unsupported Vulkan Shader pack version or backend");
        next->indexed = std::move(index.at("shaders"));
        if (!next->indexed.is_object() || next->indexed.empty())
            throw Error("Vulkan Shader pack index is empty or invalid");
        storage_ = std::move(next);
        error.clear();
        return true;
    }
    catch (const std::exception& e)
    {
        error = path.u8string() + " (Vulkan): " + e.what();
        return false;
    }
#endif
}

bool VulkanShaderAssets::Contains(const std::string& id) const
{
#if defined(GA_VULKAN_LOOSE_ASSETS)
    return storage_ && storage_->manifest.count(id) != 0;
#else
    return storage_ && (storage_->archive ? storage_->indexed.contains(id) : storage_->manifest.count(id) != 0);
#endif
}

std::shared_ptr<const ShaderAsset> VulkanShaderAssets::Load(const std::string& id, std::string& error)
{
    try
    {
        if (!storage_ || !IsShaderAssetId(id))
            throw Error("invalid Shader ID or unopened asset source");
        if (const auto cached = storage_->loaded.find(id); cached != storage_->loaded.end())
            return cached->second;

        auto asset = std::make_shared<ShaderAsset>();
        asset->id = id;
#if !defined(GA_VULKAN_LOOSE_ASSETS)
        if (storage_->archive)
        {
            if (!storage_->indexed.contains(id))
                throw Error("Shader not in pack index");
            const auto& meta = storage_->indexed.at(id);
            asset->pass = meta.at("pass");
            asset->materialDefaults = meta.at("defaults").get<decltype(asset->materialDefaults)>();
            if (asset->pass == ComputePass)
            {
                asset->compute = DecodeStage(meta.at("compute"), storage_->archive->Read(id + ".cs.spv", MaxEntrySize));
            }
            else
            {
                asset->vertex = DecodeStage(meta.at("vertex"), storage_->archive->Read(id + ".vs.spv", MaxEntrySize));
                if (meta.contains("pixel"))
                    asset->pixel = DecodeStage(meta.at("pixel"), storage_->archive->Read(id + ".ps.spv", MaxEntrySize));
            }
        }
        else
#endif
        {
            const auto found = storage_->manifest.find(id);
            if (found == storage_->manifest.end())
                throw Error("Shader manifest not found");
            const auto& manifest = found->second;
            asset->pass = manifest.pass;
            asset->materialDefaults = manifest.defaults;
            const auto dir = manifest.path.parent_path();
            const auto load = [&](ShaderStageBinary& binary, ShaderStage stage, const char* suffix,
                                  const ShaderStageSource& source) -> VulkanShaderReflection {
                if (storage_->fromAssetFs)
                {
                    const std::string spvPath = storage_->assetRoot.empty()
                        ? (id + suffix)
                        : (storage_->assetRoot + "/" + id + suffix);
                    binary.bytecode = ReadAssetBytes(spvPath, MaxEntrySize);
                }
                else
                {
                    binary.bytecode = FileSystem::ReadLocalBytes(dir / (id + suffix), MaxEntrySize);
                }
                auto refl = ReflectVulkanShader(binary.bytecode.data(), binary.bytecode.size(), stage, &binary);
                if (refl.entry != source.entry)
                    throw Error("SPIR-V entry point does not match the shader manifest");
                return refl;
            };
            if (manifest.pass == ComputePass && manifest.compute)
            {
                load(asset->compute, ShaderStage::Compute, ".cs.spv", *manifest.compute);
            }
            else if (manifest.vertex)
            {
                const auto vsRefl = load(asset->vertex, ShaderStage::Vertex, ".vs.spv", *manifest.vertex);
                if (manifest.pixel)
                {
                    const auto psRefl = load(asset->pixel, ShaderStage::Pixel, ".ps.spv", *manifest.pixel);
                    ValidateStageLink(vsRefl, psRefl);
                }
            }
            else
                throw Error("invalid Shader stages for pass '" + manifest.pass + "'");
        }
        ValidateLayout(*asset);
        storage_->loaded.emplace(id, asset);
        error.clear();
        return asset;
    }
    catch (const std::exception& failure)
    {
        error = id + " (Vulkan): " + failure.what();
        return {};
    }
}

#if !defined(GA_VULKAN_LOOSE_ASSETS)
bool PublishShaderPackVulkan(const fs::path& root, const fs::path& output, std::string& error)
{
    VulkanShaderAssets sources;
    if (!sources.OpenDirectory(root, error))
        return false;
    try
    {
        FileReplacement replacement(output);
        PakWriter archive(replacement.TemporaryPath());
        json shaders = json::object();
        for (const auto& item : sources.storage_->manifest)
        {
            const auto& id = item.first;
            const auto asset = sources.Load(id, error);
            if (!asset)
                throw Error(error);
            auto& metadata = shaders[id];
            if (asset->pass == ComputePass)
            {
                archive.Write(id + ".cs.spv", asset->compute.bytecode.data(), asset->compute.bytecode.size());
                metadata = {{"pass", asset->pass}, {"defaults", asset->materialDefaults},
                    {"compute", EncodeStage(asset->compute)}};
            }
            else
            {
                archive.Write(id + ".vs.spv", asset->vertex.bytecode.data(), asset->vertex.bytecode.size());
                metadata = {{"pass", asset->pass}, {"defaults", asset->materialDefaults},
                    {"vertex", EncodeStage(asset->vertex)}};
                if (!asset->pixel.bytecode.empty())
                {
                    archive.Write(id + ".ps.spv", asset->pixel.bytecode.data(), asset->pixel.bytecode.size());
                    metadata["pixel"] = EncodeStage(asset->pixel);
                }
            }
        }
        const auto index = json{{"version", PackVersion}, {"backend", "vulkan"}, {"shaders", std::move(shaders)}}.dump();
        archive.Write(IndexName, index.data(), index.size());
        archive.Finish();
        {
            VulkanShaderAssets check;
            if (!check.OpenPack(replacement.TemporaryPath(), error))
                throw Error(error);
            for (const auto& item : sources.storage_->manifest)
            {
                if (!check.Load(item.first, error))
                    throw Error(error);
            }
        }
        replacement.Commit();
        return true;
    }
    catch (const std::exception& e)
    {
        error = output.u8string() + ": " + e.what();
        return false;
    }
}
#endif

} // namespace Aurora
