#pragma once

#include "Animation/SkeletalAnimation.h"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Aurora::Animation
{

struct SkeletonMatchResult
{
    std::vector<int> targetToSource;
    std::size_t matchedCount = 0;
    int targetRootMotionJoint = -1;
};

struct RetargetOptions
{
    bool stripRootHorizontalMotion = true;
    bool stripRootVerticalMotion = false;
    bool alignRestPose = true;
    double sampleRateHz = 30.0;
};

std::string NormalizeJointName(std::string_view name);

SkeletonMatchResult MatchSkeletons(const Skeleton& source, const Skeleton& target);

std::shared_ptr<const AnimationClip> RetargetAnimationClip(const AnimationClip& sourceClip,
    const std::shared_ptr<const Skeleton>& targetSkeleton, const RetargetOptions& options,
    std::string& error);

} // namespace Aurora::Animation
