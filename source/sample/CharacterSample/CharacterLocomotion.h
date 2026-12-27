#pragma once

#include "Animation/BlendCheckpoint.h"
#include "Physics/CharacterController.h"
#include "Resource/FbxAnimationLoader.h"

#include <memory>
#include <string>
#include <vector>

namespace CharacterSample
{

enum class LocomotionState
{
    Idle = 0,
    Walk,
    Run,
    JumpStart,
    JumpLoop,
    JumpLand,
};

const char* LocomotionStateName(LocomotionState state);

struct LocomotionClips
{
    std::shared_ptr<const Aurora::Animation::AnimationClip> idle;
    std::shared_ptr<const Aurora::Animation::AnimationClip> walk;
    std::shared_ptr<const Aurora::Animation::AnimationClip> run;
    std::shared_ptr<const Aurora::Animation::AnimationClip> jumpStart;
    std::shared_ptr<const Aurora::Animation::AnimationClip> jumpLoop;
    std::shared_ptr<const Aurora::Animation::AnimationClip> jumpLand;

    std::string idleName;
    std::string walkName;
    std::string runName;
    std::string jumpStartName;
    std::string jumpLoopName;
    std::string jumpLandName;
};

class CharacterLocomotion
{
public:
    void BindClips(const std::vector<Aurora::Animation::NamedAnimationClip>& clips,
        const std::shared_ptr<const Aurora::Animation::Skeleton>& fallbackSkeleton);
    void Reset();
    nlohmann::json Capture() const;
    bool Restore(const nlohmann::json& data, std::string& error);
    void Update(const Aurora::CharacterController& controller, float dt);

    LocomotionState State() const { return state_; }
    const LocomotionClips& Clips() const { return clips_; }
    const std::vector<Aurora::Matrix4f>& JointMatrices() const { return blender_.JointMatrices(); }
    Aurora::Animation::AnimationBlender& Blender() { return blender_; }

private:
    void EnterState(LocomotionState nextState, float speed, double fadeDuration);

    LocomotionClips clips_;
    LocomotionState state_ = LocomotionState::Idle;
    Aurora::Animation::AnimationBlender blender_;
};

} // namespace CharacterSample
