#include "Core/stdheader.h"
#include "Render/Characters/SkinningRender.h"

#include "Render/RHI/Renderer.h"
#include "Scene/CGeometry.h"

#include <limits>

namespace Aurora
{

bool DeriveSkinOutputLayout(const CVertexFactory& factory, SkinOutputLayout& layout)
{
    layout = {};
    const uint32_t stride = factory.GetStride();
    if (!stride || (stride % 4) != 0)
        return false;

    bool hasPosition = false;
    bool hasNormal = false;
    uint32_t offset = 0;
    for (const auto& item : factory.mVertexLayouts)
    {
        const uint32_t size = CGeometry::GetSizeOfType(static_cast<Vertex::ElemType>(item.type));
        if (!size)
            return false;
        if (item.usage == Vertex::USAGE_POSITION && item.usageIndex == 0)
        {
            if (hasPosition || item.type != Vertex::TYPE_FLOAT3 || (offset % 4) != 0)
                return false;
            layout.positionOffsetBytes = offset;
            hasPosition = true;
        }
        else if (item.usage == Vertex::USAGE_NORMAL && item.usageIndex == 0)
        {
            if (hasNormal || item.type != Vertex::TYPE_FLOAT3 || (offset % 4) != 0)
                return false;
            layout.normalOffsetBytes = offset;
            hasNormal = true;
        }
        else if (item.usage == Vertex::USAGE_TANGENT && item.usageIndex == 0)
        {
            if (layout.hasTangent || item.type != Vertex::TYPE_FLOAT4 || (offset % 4) != 0)
                return false;
            layout.tangentOffsetBytes = offset;
            layout.hasTangent = true;
        }
        offset += size;
    }
    if (!hasPosition || !hasNormal || offset > stride)
        return false;
    layout.strideBytes = stride;
    return true;
}

std::unique_ptr<SkinnedGeometry> SkinnedGeometry::Create(const CGeometry* geometry, CVertexFactory* factory,
    const std::vector<SkinVertexInput>& vertices, const std::vector<SkinWeightInput>& weights,
    std::size_t boneCount, std::string& error)
{
    if (!GRenderDevice || !geometry || !factory)
    {
        error = "GPU skinning requires an active render device, geometry, and vertex factory.";
        return {};
    }

    SkinOutputLayout layout;
    if (!DeriveSkinOutputLayout(*factory, layout))
    {
        error = "Vertex layout is incompatible with GPU skinning.";
        return {};
    }

    const uint32_t vertexCount = geometry->GetNumVertex();
    for (const auto& vertex : vertices)
    {
        if (vertex.outputVertexIndex >= vertexCount || vertex.weightCount == 0 ||
            vertex.weightOffset > weights.size() || vertex.weightCount > weights.size() - vertex.weightOffset)
        {
            error = "Skinned vertex index or weight range is out of bounds.";
            return {};
        }
    }
    for (const auto& weight : weights)
    {
        if (weight.boneIndex >= boneCount)
        {
            error = "Skin weight references an out-of-range bone matrix.";
            return {};
        }
    }

    const bool hasSkinnedVertices = !vertices.empty();
    if (hasSkinnedVertices && (weights.empty() || boneCount == 0))
    {
        error = "Skinned geometry requires skin weights and bone matrices.";
        return {};
    }

    constexpr auto maxBufferBytes = static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)());
    if (vertices.size() > maxBufferBytes / sizeof(SkinVertexInput) ||
        weights.size() > maxBufferBytes / sizeof(SkinWeightInput) ||
        boneCount > maxBufferBytes / sizeof(Matrix4f))
    {
        error = "Skinned geometry buffers exceed the supported GPU buffer size.";
        return {};
    }

    auto result = std::unique_ptr<SkinnedGeometry>(new SkinnedGeometry());
    result->outputLayout_ = layout;
    result->boneCount_ = boneCount;
    result->skinnedVertexCount_ = vertices.size();
    result->geometry_ = GRenderDevice->CreateGeometryBuffer(geometry, factory,
        GeometryBufferDesc{true, hasSkinnedVertices});
    if (!result->geometry_)
    {
        error = "Could not create the GPU output vertex buffer for skinning.";
        return {};
    }

    if (!hasSkinnedVertices)
        return result;

    if (!result->geometry_->GetVertexBuffer())
    {
        error = "The active render device did not expose a writable vertex buffer for skinning.";
        return {};
    }

    GPUBufferDesc sourceDesc{};
    sourceDesc.byteSize = static_cast<std::uint32_t>(vertices.size() * sizeof(SkinVertexInput));
    sourceDesc.elementStride = sizeof(SkinVertexInput);
    sourceDesc.usage = GPUBufferUsage::Immutable;
    sourceDesc.bindFlags = GPU_BUFFER_BIND_SHADER_RESOURCE;
    sourceDesc.viewType = GPUBufferViewType::Structured;
    result->sourceVertices_ = GRenderDevice->CreateBuffer(sourceDesc, vertices.data());

    GPUBufferDesc weightDesc{};
    weightDesc.byteSize = static_cast<std::uint32_t>(weights.size() * sizeof(SkinWeightInput));
    weightDesc.elementStride = sizeof(SkinWeightInput);
    weightDesc.usage = GPUBufferUsage::Immutable;
    weightDesc.bindFlags = GPU_BUFFER_BIND_SHADER_RESOURCE;
    weightDesc.viewType = GPUBufferViewType::Structured;
    result->skinWeights_ = GRenderDevice->CreateBuffer(weightDesc, weights.data());

    GPUBufferDesc boneDesc{};
    boneDesc.byteSize = static_cast<std::uint32_t>(boneCount * sizeof(Matrix4f));
    boneDesc.elementStride = sizeof(Matrix4f);
    boneDesc.usage = GPUBufferUsage::Dynamic;
    boneDesc.bindFlags = GPU_BUFFER_BIND_SHADER_RESOURCE;
    boneDesc.viewType = GPUBufferViewType::Structured;
    result->boneMatrices_ = GRenderDevice->CreateBuffer(boneDesc);

    if (!result->sourceVertices_ || !result->skinWeights_ || !result->boneMatrices_)
    {
        error = "Could not create GPU input buffers for compute skinning.";
        return {};
    }

    return result;
}

} // namespace Aurora
