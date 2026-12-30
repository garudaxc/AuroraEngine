#include "Core/stdheader.h"
#include "Shader/ShaderProgram.h"
#include "Render/RHI/GPUBuffer.h"
#include "Render/RHI/Renderer.h"
#include "Resource/Texture.h"

#include <algorithm>
#include <cstring>

namespace Aurora
{
namespace
{
using Scope = ShaderScope;
using Kind = ShaderResourceKind;

struct ConstantBinding
{
    uint32_t offset;
    size_t parameter;
    bool rowMajor;
};

struct DeviceBuffer
{
    Scope scope;
    ShaderStage stage;
    uint32_t slot;
    std::unique_ptr<GPUBuffer> gpuBuffer;
    std::vector<uint8_t> bytes;
    bool uploaded = false;
    std::vector<ConstantBinding> bindings;
};

struct DeviceResource
{
    Kind kind;
    size_t parameter;
    ShaderStage stage;
    uint32_t slot;
};

size_t Index(Scope scope)
{
    return static_cast<size_t>(scope);
}
} // namespace

struct ShaderProgram::DeviceProgram
{
    std::shared_ptr<const ShaderAsset> asset;
    uint64 deviceGeneration = 0;
    std::unique_ptr<GPUShaderObject> vertex, pixel;
    std::array<std::vector<std::string>, 3> names;
    std::array<std::vector<ShaderValueType>, 3> types;
    std::vector<std::string> textureNames, samplerNames;
    std::vector<Kind> textureKinds;
    std::vector<DeviceBuffer> buffers;
    std::vector<DeviceResource> resources;
};

ShaderProgram::ShaderProgram() = default;
ShaderProgram::~ShaderProgram() = default;
ShaderProgram::ShaderProgram(ShaderProgram&&) noexcept = default;
ShaderProgram& ShaderProgram::operator=(ShaderProgram&&) noexcept = default;

bool ShaderProgram::Create(std::shared_ptr<const ShaderAsset> asset, std::string& error)
{
    if (!asset || !GRenderDevice || GRenderDevice->GetDeviceGeneration() == 0 || asset->pass == ComputePass)
    {
        error = "Render device or graphics Shader asset is missing";
        return false;
    }

    auto next = std::make_unique<DeviceProgram>();
    next->asset = std::move(asset);
    next->deviceGeneration = GRenderDevice->GetDeviceGeneration();
    next->vertex = GRenderDevice->CreateShaderStage(ShaderStage::Vertex, next->asset->id + ":VS",
        next->asset->vertex.bytecode.data(), next->asset->vertex.bytecode.size());
    const bool needsPixel = next->asset->pass != ShadowCasterPass || !next->asset->pixel.bytecode.empty();
    if (needsPixel)
    {
        next->pixel = GRenderDevice->CreateShaderStage(ShaderStage::Pixel, next->asset->id + ":PS",
            next->asset->pixel.bytecode.data(), next->asset->pixel.bytecode.size());
    }
    if (!next->vertex || (needsPixel && !next->pixel))
    {
        error = next->asset->id + ": cannot create GPU shader stages";
        return false;
    }

    for (const auto stageType : {ShaderStage::Vertex, ShaderStage::Pixel})
    {
        const auto& stage = stageType == ShaderStage::Vertex ? next->asset->vertex : next->asset->pixel;
        for (const auto& layout : stage.buffers)
        {
            GPUBufferDesc desc{};
            desc.byteSize = layout.size;
            desc.usage = GPUBufferUsage::Default;
            desc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
            auto gpuBuffer = GRenderDevice->CreateBuffer(desc);
            if (!gpuBuffer)
            {
                error = next->asset->id + ": cannot create GPU constant buffer";
                return false;
            }
            DeviceBuffer buffer{layout.scope, stageType, layout.slot, std::move(gpuBuffer),
                std::vector<uint8_t>(layout.size)};
            for (const auto& field : layout.fields)
            {
                auto& names = next->names[Index(layout.scope)];
                const auto found = std::find(names.begin(), names.end(), field.name);
                const auto param = static_cast<size_t>(found - names.begin());
                if (found == names.end())
                {
                    names.push_back(field.name);
                    next->types[Index(layout.scope)].push_back(field.type);
                }
                buffer.bindings.push_back({field.offset, param, field.rowMajor});
            }
            next->buffers.push_back(std::move(buffer));
        }
        for (const auto& resource : stage.resources)
        {
            const bool sampler = resource.kind == Kind::Sampler;
            auto& names = sampler ? next->samplerNames : next->textureNames;
            const auto found = std::find(names.begin(), names.end(), resource.name);
            const auto param = static_cast<size_t>(found - names.begin());
            if (found == names.end())
            {
                names.push_back(resource.name);
                if (!sampler)
                    next->textureKinds.push_back(resource.kind);
            }
            next->resources.push_back({resource.kind, param, stageType, resource.slot});
        }
    }
    program_ = std::move(next);
    return true;
}

bool ShaderProgram::Prepare(const CVertexFactory& factory) const
{
    return program_ && GRenderDevice &&
        program_->deviceGeneration == GRenderDevice->GetDeviceGeneration() &&
        GRenderDevice->PrepareShaderLayout(factory, *program_->vertex);
}

ShaderProgram::Parameter ShaderProgram::Find(Scope scope, std::string_view name) const
{
    if (!program_)
        return {};
    const auto& names = program_->names[Index(scope)];
    const auto found = std::find(names.begin(), names.end(), name);
    if (found == names.end())
        return {};
    const auto index = static_cast<size_t>(found - names.begin());
    return Parameter(program_->asset, scope, program_->types[Index(scope)][index], index);
}

ShaderProgram::Parameter ShaderProgram::FindShaderResource(ShaderValueType type, std::string_view name) const
{
    if (!program_ || (type != ShaderValueType::Texture2D && type != ShaderValueType::TextureCube &&
        type != ShaderValueType::Texture2DArray && type != ShaderValueType::Sampler))
        return {};
    const bool sampler = type == ShaderValueType::Sampler;
    const auto& names = sampler ? program_->samplerNames : program_->textureNames;
    const auto found = std::find(names.begin(), names.end(), name);
    if (found == names.end())
        return {};
    const auto index = static_cast<size_t>(found - names.begin());
    if (!sampler)
    {
        const Kind expectedKind = type == ShaderValueType::TextureCube
            ? Kind::TextureCube
            : (type == ShaderValueType::Texture2DArray ? Kind::Texture2DArray : Kind::Texture);
        if (program_->textureKinds[index] != expectedKind)
            return {};
    }
    return Parameter(program_->asset, Scope::Material, type, index);
}

ShaderProgram::Parameters ShaderProgram::MakeParameters(Scope scope) const
{
    Parameters params;
    if (!program_)
        return params;
    params.asset_ = program_->asset;
    params.scope_ = scope;
    for (const auto type : program_->types[Index(scope)])
        params.constants_.push_back({type, {}});
    if (scope == Scope::Material)
    {
        params.textures_.resize(program_->textureNames.size());
        params.samplers_.resize(program_->samplerNames.size());
        for (const auto& item : program_->asset->materialDefaults)
        {
            const auto parameter = Find(scope, item.first);
            if (parameter && ShaderFloatCount(parameter.type_) == item.second.size())
                params.SetConstant(parameter, parameter.type_, item.second.data());
        }
    }
    return params;
}

bool ShaderProgram::Parameters::Matches(const Parameter& parameter, ShaderValueType type) const
{
    return asset_ && parameter.scope_ == scope_ && parameter.type_ == type &&
        !asset_.owner_before(parameter.layout_) && !parameter.layout_.owner_before(asset_);
}

bool ShaderProgram::Parameters::SetConstant(const Parameter& parameter, ShaderValueType type, const float* values)
{
    if (!Matches(parameter, type))
        return false;
    std::copy_n(values, ShaderFloatCount(type), constants_[parameter.index_].values.begin());
    return true;
}

bool ShaderProgram::Parameters::Set(const Parameter& parameter, float value)
{
    return SetConstant(parameter, ShaderValueType::Float, &value);
}

bool ShaderProgram::Parameters::Set(const Parameter& parameter, const Vector2f& value)
{
    return SetConstant(parameter, ShaderValueType::Float2, value.Ptr());
}

bool ShaderProgram::Parameters::Set(const Parameter& parameter, const Vector3f& value)
{
    return SetConstant(parameter, ShaderValueType::Float3, value.Ptr());
}

bool ShaderProgram::Parameters::Set(const Parameter& parameter, const Vector4f& value)
{
    return SetConstant(parameter, ShaderValueType::Float4, value.Ptr());
}

bool ShaderProgram::Parameters::Set(const Parameter& parameter, const Matrix4f& value)
{
    return SetConstant(parameter, ShaderValueType::Matrix4x4, value.Ptr());
}

bool ShaderProgram::Parameters::SetTexture(const Parameter& parameter, Texture* texture)
{
    Texture::Type expectedType = Texture::TP_2D;
    ShaderValueType expectedValue = ShaderValueType::Texture2D;
    if (parameter.type_ == ShaderValueType::TextureCube)
    {
        expectedType = Texture::TP_CUBE;
        expectedValue = ShaderValueType::TextureCube;
    }
    else if (parameter.type_ == ShaderValueType::Texture2DArray)
    {
        expectedType = Texture::TP_2D_ARRAY;
        expectedValue = ShaderValueType::Texture2DArray;
    }
    if (!Matches(parameter, expectedValue) || (texture && texture->GetType() != expectedType))
        return false;
    textures_[parameter.index_] = texture;
    return true;
}

bool ShaderProgram::Parameters::SetSampler(const Parameter& parameter, const SamplerDesc* sampler)
{
    if (!Matches(parameter, ShaderValueType::Sampler))
        return false;
    auto& entry = samplers_[parameter.index_];
    if (sampler)
        entry = *sampler;
    else
        entry.reset();
    return true;
}

bool ShaderProgram::BindGraphicsState(const Parameters& view,
    const Parameters& material, const Parameters& object)
{
    if (!program_ || !GRenderDevice || program_->deviceGeneration != GRenderDevice->GetDeviceGeneration())
        return false;
    const std::array<const Parameters*, 3> groups{&view, &material, &object};
    for (size_t i = 0; i < groups.size(); ++i)
    {
        if (groups[i]->asset_ != program_->asset || Index(groups[i]->scope_) != i)
            return false;
    }

    GRenderDevice->BindVertexShader(program_->vertex.get());
    GRenderDevice->BindPixelShader(program_->pixel.get());
    for (auto& buffer : program_->buffers)
    {
        bool dirty = !buffer.uploaded;
        for (const auto& field : buffer.bindings)
        {
            const auto& constant = groups[Index(buffer.scope)]->constants_[field.parameter];
            const auto* value = constant.values.data();
            std::array<float, 16> transposed;
            if (constant.type == ShaderValueType::Matrix4x4 && !field.rowMajor)
            {
                for (size_t row = 0; row < 4; ++row)
                    for (size_t col = 0; col < 4; ++col)
                        transposed[col * 4 + row] = value[row * 4 + col];
                value = transposed.data();
            }
            auto* dest = buffer.bytes.data() + field.offset;
            const size_t size = ShaderFloatCount(constant.type) * sizeof(float);
            if (std::memcmp(dest, value, size) != 0)
            {
                std::memcpy(dest, value, size);
                dirty = true;
            }
        }
        if (dirty)
        {
            if (!GRenderDevice->UpdateBuffer(*buffer.gpuBuffer, buffer.bytes.data(), buffer.bytes.size()))
                return false;
            buffer.uploaded = true;
        }
        GRenderDevice->BindConstantBuffer(buffer.stage, buffer.slot, buffer.gpuBuffer.get());
    }

    bool resourcesBound = true;
    for (const auto& resource : program_->resources)
    {
        if (resource.kind != Kind::Sampler)
            GRenderDevice->BindShaderTexture(resource.stage, resource.slot, material.textures_[resource.parameter]);
        else
        {
            const auto& sampler = material.samplers_[resource.parameter];
            if (!GRenderDevice->SetShaderSampler(resource.stage, resource.slot, sampler ? &*sampler : nullptr))
                resourcesBound = false;
        }
    }
    return resourcesBound;
}

void ShaderProgram::UnbindGraphicsResources()
{
    if (!program_ || !GRenderDevice)
        return;
    for (const auto& resource : program_->resources)
    {
        if (resource.kind != Kind::Sampler)
            GRenderDevice->BindShaderTexture(resource.stage, resource.slot, nullptr);
        else
            GRenderDevice->SetShaderSampler(resource.stage, resource.slot, nullptr);
    }
}

bool ShaderProgram::Draw(const RenderOperator& draw, const Parameters& view,
    const Parameters& material, const Parameters& object)
{
    const bool bound = BindGraphicsState(view, material, object);
    const bool rendered = bound && GRenderDevice->ExecuteShaderDraw(draw, *program_->vertex);
    if (bound && program_ && GRenderDevice)
        UnbindGraphicsResources();
    return rendered;
}

bool ShaderProgram::DrawIndirect(const IndirectDrawDesc& draw, const Parameters& view,
    const Parameters& material, const Parameters& object)
{
    const bool bound = BindGraphicsState(view, material, object);
    const bool rendered = bound && GRenderDevice->ExecuteShaderDrawIndirect(draw, *program_->vertex);
    if (bound && program_ && GRenderDevice)
        UnbindGraphicsResources();
    return rendered;
}

} // namespace Aurora
