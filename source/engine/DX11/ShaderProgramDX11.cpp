#include "Core/stdheader.h"
#include "ShaderProgramDX11.h"

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cstring>

#include "Render/Renderer.h"
#include "Shader/Shader.h"

namespace Aurora
{
extern ID3D11Device* D3D11Device;
extern ID3D11DeviceContext* ImmediateContext;

std::unique_ptr<GPUShaderObject> CreateShaderStageDX11(
    bool vertex, const std::string& name, const std::vector<uint8_t>& bytecode);
int ShaderResourceBindingDX11(bool vertex, ShaderResourceKindDX11 kind, uint32_t slot);
bool PrepareShaderLayoutDX11(const CVertexFactory& factory, const std::vector<uint8_t>& bytecode);
bool ExecuteShaderDrawDX11(const RenderOperator& op, const std::vector<uint8_t>& bytecode);

namespace
{
using Microsoft::WRL::ComPtr;
using Scope = ShaderScopeDX11;
using Kind = ShaderResourceKindDX11;

struct ConstantBinding
{
    uint32_t offset;
    size_t parameter;
    bool rowMajor;
};

struct DeviceBuffer
{
    Scope scope;
    bool vertex;
    uint32_t slot;
    ComPtr<ID3D11Buffer> buffer;
    std::vector<uint8_t> bytes;
    bool uploaded = false;
    std::vector<ConstantBinding> bindings;
};

struct DeviceResource
{
    Kind kind;
    size_t parameter;
    int binding;
};

size_t Index(Scope scope)
{
    return static_cast<size_t>(scope);
}
} // namespace

struct ShaderProgramDX11::DeviceProgram
{
    std::shared_ptr<const ShaderAssetDX11> asset;
    ComPtr<ID3D11Device> device;
    std::unique_ptr<GPUShaderObject> vertex, pixel;
    std::array<std::vector<std::string>, 3> names;
    std::array<std::vector<ShaderValueType>, 3> types;
    std::vector<std::string> textureNames, samplerNames;
    std::vector<Kind> textureKinds;
    std::vector<DeviceBuffer> buffers;
    std::vector<DeviceResource> resources;
};

ShaderProgramDX11::ShaderProgramDX11() = default;
ShaderProgramDX11::~ShaderProgramDX11() = default;

bool ShaderProgramDX11::Create(std::shared_ptr<const ShaderAssetDX11> asset, std::string& error)
{
    if (!asset || !D3D11Device || asset->pass == ComputePassDX11)
    {
        error = "DX11 device or graphics Shader asset is missing";
        return false;
    }
    auto next = std::make_unique<DeviceProgram>();
    next->asset = std::move(asset);
    next->device = D3D11Device;
    next->vertex = CreateShaderStageDX11(true, next->asset->id + ":VS", next->asset->vertex.bytecode);
    const bool needsPixel = next->asset->pass != ShadowCasterPassDX11;
    if (needsPixel)
        next->pixel = CreateShaderStageDX11(false, next->asset->id + ":PS", next->asset->pixel.bytecode);
    if (!next->vertex || (needsPixel && !next->pixel))
    {
        error = next->asset->id + ": cannot create DX11 shader stages";
        return false;
    }

    for (const bool vertex : {true, false})
    {
        const auto& stage = vertex ? next->asset->vertex : next->asset->pixel;
        for (const auto& layout : stage.buffers)
        {
            DeviceBuffer buffer{layout.scope, vertex, layout.slot, {}, std::vector<uint8_t>(layout.size)};
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = layout.size;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(next->device->CreateBuffer(&desc, nullptr, buffer.buffer.GetAddressOf())))
            {
                error = next->asset->id + ": cannot create DX11 constant buffer";
                return false;
            }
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
            next->resources.push_back({resource.kind, param, ShaderResourceBindingDX11(vertex, resource.kind, resource.slot)});
        }
    }
    program_ = std::move(next);
    return true;
}

bool ShaderProgramDX11::Prepare(const CVertexFactory& factory) const
{
    return program_ && program_->device.Get() == D3D11Device &&
        PrepareShaderLayoutDX11(factory, program_->asset->vertex.bytecode);
}

ShaderProgramDX11::Parameter ShaderProgramDX11::Find(Scope scope, std::string_view name) const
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

ShaderProgramDX11::Parameter ShaderProgramDX11::FindShaderResource(ShaderValueType type, std::string_view name) const
{
    if (!program_ || (type != ShaderValueType::Texture2D && type != ShaderValueType::TextureCube &&
        type != ShaderValueType::Sampler))
        return {};
    const bool sampler = type == ShaderValueType::Sampler;
    const auto& names = sampler ? program_->samplerNames : program_->textureNames;
    const auto found = std::find(names.begin(), names.end(), name);
    if (found == names.end())
        return {};
    const auto index = static_cast<size_t>(found - names.begin());
    if (!sampler && program_->textureKinds[index] != (type == ShaderValueType::TextureCube ? Kind::TextureCube : Kind::Texture))
        return {};
    return Parameter(program_->asset, Scope::Material, type, index);
}

ShaderProgramDX11::Parameters ShaderProgramDX11::MakeParameters(Scope scope) const
{
    Parameters params;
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

bool ShaderProgramDX11::Parameters::Matches(const Parameter& parameter, ShaderValueType type) const
{
    return asset_ && parameter.scope_ == scope_ && parameter.type_ == type &&
        !asset_.owner_before(parameter.layout_) && !parameter.layout_.owner_before(asset_);
}

bool ShaderProgramDX11::Parameters::SetConstant(const Parameter& parameter, ShaderValueType type, const float* values)
{
    if (!Matches(parameter, type))
        return false;
    std::copy_n(values, ShaderFloatCount(type), constants_[parameter.index_].values.begin());
    return true;
}

bool ShaderProgramDX11::Parameters::Set(const Parameter& parameter, float value)
{
    return SetConstant(parameter, ShaderValueType::Float, &value);
}

bool ShaderProgramDX11::Parameters::Set(const Parameter& parameter, const Vector2f& value)
{
    return SetConstant(parameter, ShaderValueType::Float2, value.Ptr());
}

bool ShaderProgramDX11::Parameters::Set(const Parameter& parameter, const Vector3f& value)
{
    return SetConstant(parameter, ShaderValueType::Float3, value.Ptr());
}

bool ShaderProgramDX11::Parameters::Set(const Parameter& parameter, const Vector4f& value)
{
    return SetConstant(parameter, ShaderValueType::Float4, value.Ptr());
}

bool ShaderProgramDX11::Parameters::Set(const Parameter& parameter, const Matrix4f& value)
{
    return SetConstant(parameter, ShaderValueType::Matrix4x4, value.Ptr());
}

bool ShaderProgramDX11::Parameters::SetTexture(const Parameter& parameter, Texture* texture)
{
    const bool cube = parameter.type_ == ShaderValueType::TextureCube;
    if (!Matches(parameter, cube ? ShaderValueType::TextureCube : ShaderValueType::Texture2D) ||
        (texture && texture->GetType() != (cube ? Texture::TP_CUBE : Texture::TP_2D)))
        return false;
    textures_[parameter.index_] = texture;
    return true;
}

bool ShaderProgramDX11::Parameters::SetSampler(const Parameter& parameter, const SamplerDesc* sampler)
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

bool ShaderProgramDX11::Draw(const RenderOperator& draw, const Parameters& view,
    const Parameters& material, const Parameters& object)
{
    if (!program_ || program_->device.Get() != D3D11Device)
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
            ImmediateContext->UpdateSubresource(buffer.buffer.Get(), 0, nullptr, buffer.bytes.data(), 0, 0);
            buffer.uploaded = true;
        }
        auto* native = buffer.buffer.Get();
        if (buffer.vertex)
            ImmediateContext->VSSetConstantBuffers(buffer.slot, 1, &native);
        else
            ImmediateContext->PSSetConstantBuffers(buffer.slot, 1, &native);
    }
    bool resourcesBound = true;
    for (const auto& resource : program_->resources)
    {
        if (resource.kind != Kind::Sampler)
            GRenderDevice->BindTexture(resource.binding, material.textures_[resource.parameter]);
        else
        {
            const auto& sampler = material.samplers_[resource.parameter];
            if (!GRenderDevice->SetSampler(resource.binding, sampler ? &*sampler : nullptr))
                resourcesBound = false;
        }
    }
    const bool rendered = resourcesBound && ExecuteShaderDrawDX11(draw, program_->asset->vertex.bytecode);
    for (const auto& resource : program_->resources)
    {
        if (resource.kind != Kind::Sampler)
            GRenderDevice->BindTexture(resource.binding, nullptr);
        else
            GRenderDevice->SetSampler(resource.binding, nullptr);
    }
    return rendered;
}
} // namespace Aurora
