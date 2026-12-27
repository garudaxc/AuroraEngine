#pragma once

#include "CharacterLocomotion.h"
#include "Motion/HumanoidPose.h"
#include "Motion/MotionAgent.h"
#include "Motion/Motion.h"
#if GA_ENABLE_AUDIO
#include "Audio/AudioAgent.h"
#include "Audio/SceneAudio.h"
#endif
#include <filesystem>

namespace CharacterSample
{
// Only the inspection demo owns these services. Commands borrow their targets
// and are destroyed first when switching demos or shutting down.
class InspectionSession
{
public:
    InspectionSession(Aurora::Scene& scene, Aurora::PhysicsWorld& physics,
        Aurora::CharacterController& controller, CharacterLocomotion& locomotion);
    bool Initialize(const Aurora::Animation::Skeleton& skeleton, const std::filesystem::path& catalog,
        Aurora::AgentServer* server, bool offline, std::string& error);
    void SwitchActor();
    void ToggleDoor(std::string& error);
    bool Advance(float dt, const Aurora::CharacterMoveInput& move, std::string& error);
    void ResetListener() { listenerValid_ = false; }
    bool IsWalker() const { return walkerSelected_; }
    Aurora::Vector3f FollowTarget(float humanHeight) const;
    const std::vector<Aurora::Matrix4f>& Matrices() const;
    nlohmann::json Status() const;
    nlohmann::json WalkerState() const;
    nlohmann::json Capture() const;
    // Restore the door before CharacterController refreshes contacts. The
    // post-process pose needs the restored controller and animation blender.
    bool RestoreMotion(const nlohmann::json& state, std::string& error);
    bool RestorePoseAndAudio(const nlohmann::json& state, std::string& error);

    // Return the final character matrix after publishing the controller and camera.
    std::function<Aurora::Matrix4f(float)> publish;

private:
    void SyncOutput();
    void UpdateActor(float dt, const std::vector<Aurora::Motion::Capsule>& actors);
    bool Pose(const Aurora::Matrix4f& world, float dt);
    std::string Instance(const char* path) const;

    Aurora::Scene& scene_;
    Aurora::PhysicsWorld& physics_;
    Aurora::CharacterController& controller_;
    CharacterLocomotion& locomotion_;
    Aurora::Motion::Runtime motion_;
    Aurora::Motion::HumanoidPose pose_;
    Aurora::CharacterMoveInput move_{};
    bool walkerSelected_ = false;
    bool listenerValid_ = false;
#if GA_ENABLE_AUDIO
    Aurora::Audio::SceneAudio sound_;
    Aurora::Vector3f lastEye_ = Aurora::Vector3f::ZERO;
    std::unique_ptr<Aurora::Audio::Commands> audioCommands_;
#endif
    std::unique_ptr<Aurora::Motion::Commands> motionCommands_;
};
} // namespace CharacterSample
