#include "Core/stdheader.h"
#include "DX11/SkinningPassDX11.h"
#include "DX11/GPUBufferDX11.h"
#include "Render/Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

namespace Aurora
{
extern ID3D11Device* D3D11Device;
extern ID3D11DeviceContext* ImmediateContext;

namespace
{

constexpr std::uint32_t ThreadsPerGroup = 64;
constexpr std::uint32_t MaxGroupsPerDispatch = D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
constexpr std::uint32_t MaxVerticesPerDispatch = MaxGroupsPerDispatch * ThreadsPerGroup;

struct SkinningParams
{
    std::uint32_t vertexOffset = 0;
    std::uint32_t vertexCount = 0;
    std::uint32_t vertexStrideBytes = 0;
    std::uint32_t positionOffsetBytes = 0;
    std::uint32_t normalOffsetBytes = 0;
    std::uint32_t tangentOffsetBytes = 0;
    float invRadius = 1.0f;
    std::uint32_t hasTangent = 0;
};

static_assert(sizeof(SkinningParams) == 32);

bool HasResource(const ShaderStageDX11& stage, const char* name, ShaderResourceKindDX11 kind, std::uint32_t slot)
{
    return std::any_of(stage.resources.begin(), stage.resources.end(), [&](const ShaderResourceDX11& resource) {
        return resource.name == name && resource.kind == kind && resource.slot == slot;
    });
}

bool ValidateSkinningShader(const ShaderAssetDX11& asset, std::string& error)
{
    if (asset.pass != ComputePassDX11 || asset.compute.bytecode.empty())
    {
        error = "The DX11 skinning pass requires a Compute Shader asset.";
        return false;
    }
    const auto& stage = asset.compute;
    const bool validCb = stage.buffers.size() == 1 && stage.buffers[0].slot == 0 &&
        stage.buffers[0].size == sizeof(SkinningParams);
    const bool validResources =
        HasResource(stage, "SourceVertices", ShaderResourceKindDX11::StructuredBuffer, 0) &&
        HasResource(stage, "SkinWeights", ShaderResourceKindDX11::StructuredBuffer, 1) &&
        HasResource(stage, "BoneMatrices", ShaderResourceKindDX11::StructuredBuffer, 2) &&
        HasResource(stage, "OutputVertices", ShaderResourceKindDX11::RWByteAddressBuffer, 0);
    if (!validCb || !validResources)
    {
        error = asset.id + ": unexpected DX11 compute skinning shader bindings.";
        return false;
    }
    return true;
}

} // namespace

struct SkinningPassDX11::Resources
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    std::shared_ptr<const ShaderAssetDX11> asset;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    std::unique_ptr<GPUBuffer> constants;
};

SkinningPassDX11::SkinningPassDX11() = default;
SkinningPassDX11::~SkinningPassDX11() = default;

void SkinningPassDX11::Reset()
{
    resources_.reset();
}

bool SkinningPassDX11::Execute(const std::shared_ptr<const ShaderAssetDX11>& shader, SkinnedGeometry& geometry,
    const std::vector<Matrix4f>& boneMatrices, float invRadius, std::string& error)
{
    error.clear();
    if (geometry.SkinnedVertexCount() == 0)
        return true;

    if (!D3D11Device || !ImmediateContext || !GRenderDevice)
    {
        error = "DX11 device is unavailable for compute skinning.";
        return false;
    }
    if (D3D11Device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
    {
        error = "DX11 compute skinning requires feature level 11.0 or higher.";
        return false;
    }
    if (!shader || !ValidateSkinningShader(*shader, error))
    {
        if (error.empty())
            error = "The DX11 skinning compute shader is missing.";
        return false;
    }
    if (!std::isfinite(invRadius) || invRadius <= 0.0f || boneMatrices.size() != geometry.BoneCount())
    {
        error = "Invalid bone palette or scale for compute skinning.";
        return false;
    }

    auto* sourceVertices = AsGPUBufferDX11(geometry.SourceVertexBuffer());
    auto* skinWeights = AsGPUBufferDX11(geometry.SkinWeightBuffer());
    auto* boneBuffer = AsGPUBufferDX11(geometry.BoneMatrixBuffer());
    auto* outputBuffer = geometry.GeometryBuffer() ? AsGPUBufferDX11(geometry.GeometryBuffer()->GetVertexBuffer()) : nullptr;
    if (!sourceVertices || !skinWeights || !boneBuffer || !outputBuffer ||
        !sourceVertices->IsCurrentDevice() || !skinWeights->IsCurrentDevice() ||
        !boneBuffer->IsCurrentDevice() || !outputBuffer->IsCurrentDevice() ||
        !sourceVertices->SRV() || !skinWeights->SRV() || !boneBuffer->SRV() || !outputBuffer->UAV())
    {
        error = "Skinned geometry GPU buffers are unavailable or belong to a previous device.";
        return false;
    }

    if (!resources_ || resources_->device.Get() != D3D11Device || resources_->asset != shader)
    {
        auto next = std::make_unique<Resources>();
        next->device = D3D11Device;
        next->asset = shader;
        const HRESULT hr = D3D11Device->CreateComputeShader(shader->compute.bytecode.data(),
            shader->compute.bytecode.size(), nullptr, next->shader.GetAddressOf());
        if (FAILED(hr))
        {
            error = shader->id + ": could not create DX11 compute shader.";
            return false;
        }
        GPUBufferDesc cbDesc{};
        cbDesc.byteSize = sizeof(SkinningParams);
        cbDesc.usage = GPUBufferUsage::Dynamic;
        cbDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
        next->constants = GRenderDevice->CreateBuffer(cbDesc);
        if (!next->constants)
        {
            error = shader->id + ": could not create DX11 compute constant buffer.";
            return false;
        }
        resources_ = std::move(next);
    }

    if (!GRenderDevice->UpdateBuffer(*geometry.BoneMatrixBuffer(), boneMatrices.data(),
        boneMatrices.size() * sizeof(Matrix4f)))
    {
        error = "Could not upload skinning bone matrices to DX11.";
        return false;
    }

    auto* constantsDx = AsGPUBufferDX11(resources_->constants.get());
    if (!constantsDx || !constantsDx->IsCurrentDevice())
    {
        error = "Compute skinning constant buffer is unavailable.";
        return false;
    }

    // Unbind IA slot 0 defensively before binding the vertex buffer as a CS UAV.
    ID3D11Buffer* nullVb = nullptr;
    UINT zero = 0;
    ImmediateContext->IASetVertexBuffers(0, 1, &nullVb, &zero, &zero);

    const std::array<ID3D11ShaderResourceView*, 3> srvs{
        sourceVertices->SRV(), skinWeights->SRV(), boneBuffer->SRV()};
    ID3D11UnorderedAccessView* uav = outputBuffer->UAV();
    ID3D11Buffer* cb = constantsDx->Buffer();

    ImmediateContext->CSSetShader(resources_->shader.Get(), nullptr, 0);
    ImmediateContext->CSSetShaderResources(0, static_cast<UINT>(srvs.size()), srvs.data());
    ImmediateContext->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    ImmediateContext->CSSetConstantBuffers(0, 1, &cb);

    const auto& layout = geometry.OutputLayout();
    const std::size_t totalVertices = geometry.SkinnedVertexCount();
    bool dispatched = true;
    for (std::size_t offset = 0; offset < totalVertices; offset += MaxVerticesPerDispatch)
    {
        const auto batch = static_cast<std::uint32_t>((std::min<std::size_t>)(
            MaxVerticesPerDispatch, totalVertices - offset));
        const SkinningParams params{
            static_cast<std::uint32_t>(offset),
            batch,
            layout.strideBytes,
            layout.positionOffsetBytes,
            layout.normalOffsetBytes,
            layout.tangentOffsetBytes,
            invRadius,
            layout.hasTangent ? 1u : 0u,
        };
        if (!GRenderDevice->UpdateBuffer(*resources_->constants, &params, sizeof(params)))
        {
            error = "Could not update DX11 skinning constants.";
            dispatched = false;
            break;
        }
        const UINT groups = (batch + ThreadsPerGroup - 1) / ThreadsPerGroup;
        ImmediateContext->Dispatch(groups, 1, 1);
    }

    // Release CS bindings immediately so subsequent passes can bind the skinned VB cleanly.
    ID3D11UnorderedAccessView* nullUav = nullptr;
    const std::array<ID3D11ShaderResourceView*, 3> nullSrvs{};
    ID3D11Buffer* nullCb = nullptr;
    ImmediateContext->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
    ImmediateContext->CSSetShaderResources(0, static_cast<UINT>(nullSrvs.size()), nullSrvs.data());
    ImmediateContext->CSSetConstantBuffers(0, 1, &nullCb);
    ImmediateContext->CSSetShader(nullptr, nullptr, 0);

    return dispatched;
}

} // namespace Aurora
