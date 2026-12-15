#pragma once

#include "Animation/SkeletalAnimation.h"
#include "Animation/SkeletonRetarget.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace Aurora::Animation
{

struct NamedAnimationClip
{
    std::string name;
    std::string sourceFile;
    std::shared_ptr<const AnimationClip> clip;
    std::size_t matchedJoints = 0;
};

bool LoadFbxAnimationClips(const std::filesystem::path& path, std::vector<NamedAnimationClip>& outClips,
    std::string& error);

bool LoadRetargetedFbxClips(const std::filesystem::path& path,
    const std::shared_ptr<const Skeleton>& targetSkeleton, const RetargetOptions& options,
    std::vector<NamedAnimationClip>& outClips, std::string& error);

} // namespace Aurora::Animation
