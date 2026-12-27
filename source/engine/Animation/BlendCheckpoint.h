#pragma once
#include "Animation/SkeletalAnimation.h"
#include "tinygltf/json.hpp"
#include <map>

namespace Aurora::Animation
{
// Stable game-defined keys; the calling asset library retains the clip versions.
using ClipTable = std::map<std::string, std::shared_ptr<const AnimationClip>>;
struct BlendCheckpoint
{
    static nlohmann::json Save(const AnimationBlender& blender, const ClipTable& table);
    static bool Restore(AnimationBlender& blender, const ClipTable& table, const nlohmann::json& state,
                        std::string& error);
};
} // namespace Aurora::Animation
