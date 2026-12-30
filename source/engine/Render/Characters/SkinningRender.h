#pragma once

#include "Math/Matrix.h"
#include "Render/RHI/GPUBuffer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

class CGeometry;
class CGPUGeometryBuffer;
class CVertexFactory;

struct SkinVertexInput
{
    std::array<float, 3> bindPosition{};
    std::uint32_t outputVertexIndex = 0;
    std::array<float, 3> bindNormal{};
    std::uint32_t weightOffset = 0;
    std::array<float, 3> bindTangent{};
    std::uint32_t weightCount = 0;
    std::array<float, 3> bindBitangent{};
    std::uint32_t flags = 0;
};

struct SkinWeightInput
{
    std::uint32_t boneIndex = 0;
    float weight = 0.0f;
};

static_assert(sizeof(SkinVertexInput) == 64);
static_assert(sizeof(SkinWeightInput) == 8);

struct SkinOutputLayout
{
    std::uint32_t strideBytes = 0;
    std::uint32_t positionOffsetBytes = 0;
    std::uint32_t normalOffsetBytes = 0;
    std::uint32_t tangentOffsetBytes = 0;
    bool hasTangent = false;
};

bool DeriveSkinOutputLayout(const CVertexFactory& factory, SkinOutputLayout& layout);

class SkinnedGeometry
{
public:
    static std::unique_ptr<SkinnedGeometry> Create(const CGeometry* geometry, CVertexFactory* factory,
        const std::vector<SkinVertexInput>& vertices, const std::vector<SkinWeightInput>& weights,
        std::size_t boneCount, std::string& error);

    CGPUGeometryBuffer* GeometryBuffer() const { return geometry_.get(); }
    const GPUBuffer* SourceVertexBuffer() const { return sourceVertices_.get(); }
    const GPUBuffer* SkinWeightBuffer() const { return skinWeights_.get(); }
    GPUBuffer* BoneMatrixBuffer() const { return boneMatrices_.get(); }
    const SkinOutputLayout& OutputLayout() const { return outputLayout_; }
    std::size_t BoneCount() const { return boneCount_; }
    std::size_t SkinnedVertexCount() const { return skinnedVertexCount_; }

private:
    std::unique_ptr<CGPUGeometryBuffer> geometry_;
    std::unique_ptr<GPUBuffer> sourceVertices_;
    std::unique_ptr<GPUBuffer> skinWeights_;
    std::unique_ptr<GPUBuffer> boneMatrices_;
    SkinOutputLayout outputLayout_;
    std::size_t boneCount_ = 0;
    std::size_t skinnedVertexCount_ = 0;
};

} // namespace Aurora
