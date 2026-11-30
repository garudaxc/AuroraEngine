#pragma once

#include "Animation/SkeletalAnimation.h"

#include <atomic>
#include <filesystem>
#include <optional>

struct ufbx_scene;
struct ufbx_node;
struct ufbx_load_opts;

namespace FbxViewer
{

struct FbxAnimationRig
{
    std::shared_ptr<const Aurora::Animation::Skeleton> skeleton;
    std::vector<std::string> jointPaths;
};

struct FbxModelRig
{
    std::shared_ptr<const FbxAnimationRig> animation;
    std::vector<int> jointByNode;
};

struct SkinWeight
{
    std::size_t slot;
    float weight;
};

struct SkinCorner
{
    Aurora::Vector3f position;
    Aurora::Vector3f normal;
    std::size_t point;
};

struct FbxSkinMesh
{
    std::shared_ptr<const Aurora::Animation::SkinBinding> binding;
    std::vector<std::vector<SkinWeight>> weights;
    std::vector<SkinCorner> corners;
    Aurora::Matrix3f worldToGeometry;
};

struct FbxClipInfo
{
    std::filesystem::path file;
    std::string name;
    std::size_t stack;
    double duration;
};

struct FbxClipCatalog
{
    std::vector<FbxClipInfo> clips;
    std::string error;
};

void SetFbxAnimationSpace(ufbx_load_opts& options);
FbxModelRig ReadFbxModelRig(const ufbx_scene& scene, std::string& error);
std::optional<FbxSkinMesh> ReadFbxMeshSkin(const ufbx_node& node, const FbxModelRig& rig, std::string& error);
FbxClipCatalog ScanFbxClips(const std::filesystem::path& model, const FbxAnimationRig& rig,
    const std::atomic_bool& cancelled);
std::shared_ptr<const Aurora::Animation::AnimationClip> LoadFbxClip(const FbxClipInfo& info,
    const FbxAnimationRig& rig, std::string& error);

} // namespace FbxViewer
