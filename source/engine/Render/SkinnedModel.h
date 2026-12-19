#pragma once

#include "Animation/SkeletalAnimation.h"
#include "Render/ShadowRender.h"
#include "Render/SkinningPass.h"
#include "Render/SkinningRender.h"
#include "Resource/GltfSceneLoader.h"
#include "Resource/Texture.h"
#include "Shader/ShaderProgram.h"

#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

struct PbrMaterialBindingHandles
{
    ShaderProgram::Parameter baseTexture;
    ShaderProgram::Parameter normalMap;
    ShaderProgram::Parameter metallicMap;
    ShaderProgram::Parameter roughnessMap;
    ShaderProgram::Parameter opacityMap;
    ShaderProgram::Parameter emissiveMap;
    ShaderProgram::Parameter aoMap;
    ShaderProgram::Parameter alphaCutoff;
    ShaderProgram::Parameter baseSampler;

    void Find(const ShaderProgram& program);
};

class SkinnedModel
{
public:
    bool CreateFromGltf(const GltfSkinnedScene& scene, std::string& error);
    void Reset();

    bool UpdateSkinning(SkinningPass& pass, const std::shared_ptr<const ShaderAsset>& skinningShader,
        const std::vector<Matrix4f>& jointToSkeleton, std::string& error);

    std::vector<ShadowCasterDraw> BuildShadowCasters(const Matrix4f& world) const;
    bool Draw(ShaderProgram& program, const ShaderProgram::Parameters& viewParams,
        ShaderProgram::Parameters& materialParams, ShaderProgram::Parameters& objectParams,
        const PbrMaterialBindingHandles& handles, const ShaderProgram::Parameter& worldParam,
        const ShaderProgram::Parameter& normalParam, const Matrix4f& world) const;
    bool DrawGBuffer(ShaderProgram& program, const ShaderProgram::Parameters& viewParams,
        ShaderProgram::Parameters& materialParams, ShaderProgram::Parameters& objectParams,
        const PbrMaterialBindingHandles& handles, const ShaderProgram::Parameter& worldParam,
        const ShaderProgram::Parameter& normalParam, const Matrix4f& world) const;

    const std::shared_ptr<const Animation::Skeleton>& Skeleton() const { return skeleton_; }
    const CVertexFactory& VertexFactory() const { return vertexFactory_; }
    CGPUGeometryBuffer* GeometryBuffer() const { return skinnedGeometry_ ? skinnedGeometry_->GeometryBuffer() : nullptr; }
    std::uint32_t VertexCount() const { return totalVertexCount_; }
    std::uint32_t TotalIndexCount() const { return totalIndexCount_; }
    const AABB& RestBounds() const { return restBounds_; }
    float GroundOffsetZ() const { return groundOffsetZ_; }
    float CharacterHeight() const { return characterHeight_; }
    std::size_t SubMeshCount() const { return subMeshes_.size(); }

private:
    struct MaterialSlotGpu
    {
        std::unique_ptr<Texture> ownedBase;
        std::unique_ptr<Texture> ownedNormal;
        std::unique_ptr<Texture> ownedMetallic;
        std::unique_ptr<Texture> ownedRoughness;
        std::unique_ptr<Texture> ownedOpacity;
        std::unique_ptr<Texture> ownedEmissive;
        std::unique_ptr<Texture> ownedAo;

        Texture* base = nullptr;
        Texture* normal = nullptr;
        Texture* metallic = nullptr;
        Texture* roughness = nullptr;
        Texture* opacity = nullptr;
        Texture* emissive = nullptr;
        Texture* ao = nullptr;
        float alphaCutoff = 0.0f;
    };

    CVertexFactory vertexFactory_;
    std::shared_ptr<const Animation::Skeleton> skeleton_;
    std::vector<std::shared_ptr<const Animation::SkinBinding>> skinBindings_;
    std::vector<std::size_t> bindingBoneOffsets_;
    std::size_t totalSkinBones_ = 0;
    std::unique_ptr<SkinnedGeometry> skinnedGeometry_;
    std::vector<Matrix4f> boneMatrices_;
    std::vector<GltfSubMeshData> subMeshes_;
    std::uint32_t totalVertexCount_ = 0;
    std::uint32_t totalIndexCount_ = 0;

    std::unique_ptr<Texture> defaultWhite_;
    std::unique_ptr<Texture> defaultBlack_;
    std::unique_ptr<Texture> defaultFlatNormal_;
    std::vector<MaterialSlotGpu> materials_;
    MaterialSlotGpu fallbackMaterial_;

    AABB restBounds_;
    float groundOffsetZ_ = 0.0f;
    float characterHeight_ = 1.0f;
};

} // namespace Aurora
