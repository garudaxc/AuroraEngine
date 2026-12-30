#pragma once

#include "Animation/SkeletalAnimation.h"
#include "Animation/SkeletonRetarget.h"
#include "Render/Characters/SkinningRender.h"
#include "Resource/FbxAnimationLoader.h"
#include "Scene/AABB.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

struct GltfTextureImage
{
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

struct GltfMaterialData
{
    std::string name;
    std::array<float, 4> baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallicFactor = 1.0f;
    float roughnessFactor = 1.0f;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    std::array<float, 3> emissiveFactor{0.0f, 0.0f, 0.0f};
    float alphaCutoff = 0.0f;
    bool alphaMask = false;
    bool doubleSided = false;

    int baseColorImage = -1;
    int metallicRoughnessImage = -1;
    int normalImage = -1;
    int occlusionImage = -1;
    int emissiveImage = -1;
};

struct GltfVertexData
{
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
    std::array<float, 4> tangent{};
    std::array<float, 2> uv0{};
};

struct GltfSubMeshData
{
    std::uint32_t firstIndex = 0;
    std::uint32_t indexCount = 0;
    int materialIndex = -1;
    std::size_t skinBindingIndex = 0;
    std::size_t boneOffset = 0;
};

struct GltfSkinnedScene
{
    std::shared_ptr<const Animation::Skeleton> skeleton;
    std::vector<GltfVertexData> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<GltfSubMeshData> subMeshes;
    std::vector<std::shared_ptr<const Animation::SkinBinding>> skinBindings;
    std::vector<std::size_t> bindingBoneOffsets;
    std::size_t totalSkinBones = 0;
    std::vector<SkinVertexInput> skinVertices;
    std::vector<SkinWeightInput> skinWeights;

    std::vector<GltfTextureImage> images;
    std::vector<GltfMaterialData> materials;
    std::vector<Animation::NamedAnimationClip> animations;

    AABB restBounds;
    float groundOffsetZ = 0.0f;
    float characterHeight = 0.0f;
};

bool LoadGltfSkinnedScene(const std::filesystem::path& path, GltfSkinnedScene& outScene, std::string& error);

bool LoadRetargetedGltfClips(const std::filesystem::path& path,
    const std::shared_ptr<const Animation::Skeleton>& targetSkeleton,
    const Animation::RetargetOptions& options,
    std::vector<Animation::NamedAnimationClip>& outClips, std::string& error);

} // namespace Aurora
