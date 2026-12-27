#pragma once
#include "Motion/MotionPose.h"

namespace Aurora
{
class PhysicsWorld;
namespace Motion
{
struct HumanoidRig
{
    std::array<std::string, 3> arm, leg;
    float ankleHeight = .085f, probeRange = .35f, blendSeconds = .15f;
};
struct PoseGoals
{
    Vector3f handTarget = Vector3f::ZERO, elbowPole = Vector3f::ZERO;
    Vector3f forward = Vector3f::UNIT_Y;
    float handWeight = 0, footWeight = 1;
    bool grounded = true;
};

// Post-process the animation pose only. Root motion remains owned by the host.
// Rig names are upper, lower and tip, in direct parent order.
class HumanoidPose
{
public:
    bool Bind(const Animation::Skeleton& skeleton, const HumanoidRig& rig, std::string& error);
    bool Update(const Animation::AnimationBlender& blender, const Matrix4f& characterWorld, const PhysicsWorld& physics,
                const PoseGoals& goals, float dt);
    const std::vector<Matrix4f>& Matrices(const Animation::AnimationBlender& base) const;
    const Limb& Hand() const { return hand_; }
    const Limb& Foot() const { return foot_; }
    nlohmann::json Capture() const;
    bool Restore(const nlohmann::json& state, std::string& error);

private:
    HumanoidRig rig_;
    const Animation::Skeleton* skeleton_ = nullptr;
    SkeletonPose pose_;
    Limb hand_, foot_;
    LimbTarget reach_, plant_;
};
} // namespace Motion
} // namespace Aurora
