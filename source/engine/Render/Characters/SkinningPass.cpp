#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/Characters/SkinningPass.h"
#include "Render/RHI/Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace Aurora
{
namespace
{

constexpr std::uint32_t ThreadsPerGroup = 64;
constexpr std::uint32_t MaxGroupsPerDispatch = 65535;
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

bool HasResource(const ShaderStageBinary& stage, const char* name, ShaderResourceKind kind, std::uint32_t slot)
{
    return std::any_of(stage.resources.begin(), stage.resources.end(), [&](const ShaderResource& resource) {
        return resource.name == name && resource.kind == kind && resource.slot == slot;
    });
}

bool ValidateSkinningShader(const ShaderAsset& asset, std::string& error)
{
    if (asset.pass != ComputePass || asset.compute.bytecode.empty())
    {
        error = "The skinning pass requires a Compute Shader asset.";
        return false;
    }
    const auto& stage = asset.compute;
    const bool validCb = stage.buffers.size() == 1 && stage.buffers[0].slot == 0 &&
        stage.buffers[0].size == sizeof(SkinningParams);
    const bool validResources =
        HasResource(stage, "SourceVertices", ShaderResourceKind::StructuredBuffer, 0) &&
        HasResource(stage, "SkinWeights", ShaderResourceKind::StructuredBuffer, 1) &&
        HasResource(stage, "BoneMatrices", ShaderResourceKind::StructuredBuffer, 2) &&
        HasResource(stage, "OutputVertices", ShaderResourceKind::RWByteAddressBuffer, 0);
    if (!validCb || !validResources)
    {
        error = asset.id + ": unexpected compute skinning shader bindings.";
        return false;
    }
    return true;
}

} // namespace

struct SkinningPass::Resources
{
    std::uint64_t deviceGeneration = 0;
    std::shared_ptr<const ShaderAsset> asset;
    std::unique_ptr<GPUShaderObject> shader;
    std::unique_ptr<GPUBuffer> constants;
};

SkinningPass::SkinningPass() = default;
SkinningPass::~SkinningPass() = default;

void SkinningPass::Reset()
{
    resources_.reset();
}

bool SkinningPass::Execute(const std::shared_ptr<const ShaderAsset>& shader, SkinnedGeometry& geometry,
    const std::vector<Matrix4f>& boneMatrices, float invRadius, std::string& error, bool recordInFrame)
{
    GA_PROFILE_SCOPE_CAT("SkinningPass::Execute", ProfileCategory::Skinning);
    error.clear();
    if (geometry.SkinnedVertexCount() == 0)
        return true;

    const std::uint64_t generation = GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0;
    if (!GRenderDevice || generation == 0)
    {
        error = "Render device is unavailable for compute skinning.";
        return false;
    }
    if (!GRenderDevice->SupportsCompute())
    {
        error = "Compute skinning requires a compute-capable render device.";
        return false;
    }
    if (!shader || !ValidateSkinningShader(*shader, error))
    {
        if (error.empty())
            error = "The skinning compute shader is missing.";
        return false;
    }
    if (!std::isfinite(invRadius) || invRadius <= 0.0f || boneMatrices.size() != geometry.BoneCount())
    {
        error = "Invalid bone palette or scale for compute skinning.";
        return false;
    }

    const GPUBuffer* sourceVertices = geometry.SourceVertexBuffer();
    const GPUBuffer* skinWeights = geometry.SkinWeightBuffer();
    GPUBuffer* boneBuffer = geometry.BoneMatrixBuffer();
    GPUBuffer* outputBuffer = geometry.GeometryBuffer() ? geometry.GeometryBuffer()->GetVertexBuffer() : nullptr;
    if (!sourceVertices || !skinWeights || !boneBuffer || !outputBuffer)
    {
        error = "Skinned geometry GPU buffers are unavailable or belong to a previous device.";
        return false;
    }

    if (!resources_ || resources_->deviceGeneration != generation || resources_->asset != shader)
    {
        auto next = std::make_unique<Resources>();
        next->deviceGeneration = generation;
        next->asset = shader;
        next->shader = GRenderDevice->CreateShaderStage(ShaderStage::Compute, shader->id + ":CS",
            shader->compute.bytecode.data(), shader->compute.bytecode.size());
        if (!next->shader)
        {
            error = shader->id + ": could not create compute shader.";
            return false;
        }
        GPUBufferDesc cbDesc{};
        cbDesc.byteSize = sizeof(SkinningParams);
        cbDesc.usage = GPUBufferUsage::Dynamic;
        cbDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
        next->constants = GRenderDevice->CreateBuffer(cbDesc);
        if (!next->constants)
        {
            error = shader->id + ": could not create compute constant buffer.";
            return false;
        }
        resources_ = std::move(next);
    }

    if (!GRenderDevice->UpdateBuffer(*boneBuffer, boneMatrices.data(),
        boneMatrices.size() * sizeof(Matrix4f)))
    {
        error = "Could not upload skinning bone matrices.";
        return false;
    }

    const std::array<ComputeBufferBinding, 3> srvs{{{0, sourceVertices}, {1, skinWeights}, {2, boneBuffer}}};
    const ComputeRWBufferBinding uavs[] = {{0, outputBuffer}};
    const ComputeBufferBinding constants[] = {{0, resources_->constants.get()}};

    const auto& layout = geometry.OutputLayout();
    const std::size_t totalVertices = geometry.SkinnedVertexCount();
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
            error = "Could not update skinning constants.";
            return false;
        }

        ComputeDispatchDesc dispatch{};
        dispatch.shader = resources_->shader.get();
        dispatch.srvBuffers = srvs.data();
        dispatch.srvBufferCount = static_cast<std::uint32_t>(srvs.size());
        dispatch.uavBuffers = uavs;
        dispatch.uavBufferCount = 1;
        dispatch.constantBuffers = constants;
        dispatch.constantCount = 1;
        dispatch.groupCountX = (batch + ThreadsPerGroup - 1) / ThreadsPerGroup;
        dispatch.groupCountY = 1;
        dispatch.groupCountZ = 1;
        dispatch.debugName = "SkinningCompute";
        dispatch.recordInFrame = recordInFrame;
        if (!GRenderDevice->DispatchCompute(dispatch))
        {
            error = "Skinned geometry GPU buffers are unavailable or belong to a previous device.";
            return false;
        }
    }

    return true;
}

} // namespace Aurora
