#include "Motion/HumanoidPose.h"
#include "Motion/MotionDetail.h"
#include <algorithm>

namespace Aurora::Motion
{
bool HumanoidPose::Bind(const Animation::Skeleton& skeleton, const HumanoidRig& rig, std::string& error)
{
    Limb arm, leg;
    if (!arm.Bind(skeleton, rig.arm, error) || !leg.Bind(skeleton, rig.leg, error))
        return false;
    if (!(rig.blendSeconds >= 0 && rig.ankleHeight >= 0 && rig.probeRange > 0))
    {
        error = "invalid foot probe or IK blend";
        return false;
    }
    for (auto joint : arm.joints)
        for (auto other : leg.joints)
            if (joint == other)
            {
                error = "arm and leg may not write the same joints";
                return false;
            }
    std::vector<Animation::LocalTransform> rest;
    for (auto& joint : skeleton.Joints())
        rest.push_back(joint.rest);
    std::vector<Matrix4f> matrices;
    if (!Animation::LocalToSkeleton(skeleton, rest, matrices))
        return false;
    rig_ = rig;
    skeleton_ = &skeleton;
    hand_ = arm;
    foot_ = leg;
    reach_.weight = plant_.weight = 0;
    plant_.localUp =
        Transform::FromMatrix(matrices[leg.joints.back()]).GetRotation().Inverse().Transform(Vector3f::UNIT_Z);
    return true;
}

bool HumanoidPose::Update(const Animation::AnimationBlender& blender, const Matrix4f& world,
                          const PhysicsWorld& physics, const PoseGoals& goals, float dt)
{
    if (!skeleton_ || !blender.CurrentClip() || blender.CurrentClip()->Target().get() != skeleton_ ||
        !std::isfinite(dt) || dt < 0 || !pose_.Begin(*skeleton_, world, blender.LocalPose()))
        return false;
    if (dt > 0)
    {
        auto blend = [&](float old, float target)
        {
            const float step = rig_.blendSeconds > 0 ? dt / rig_.blendSeconds : 1.f;
            return old + std::clamp(std::clamp(target, 0.f, 1.f) - old, -step, step);
        };
        if (goals.handWeight > 0)
        {
            reach_.position = goals.handTarget;
            reach_.pole = goals.elbowPole;
        }
        reach_.weight = blend(reach_.weight, goals.handWeight);
        const auto base = pose_.Position(foot_.joints[2]);
        float weight = 0;
        PhysicsHit hit;
        if (goals.grounded && goals.footWeight > 0 &&
            physics.Raycast(base + Vector3f::UNIT_Z * rig_.probeRange, -Vector3f::UNIT_Z,
                            2 * rig_.probeRange + rig_.ankleHeight, kPhysicsMaskTerrain | kPhysicsMaskStatic, hit,
                            InvalidNodeId, true) &&
            hit.normal.z > .6f)
        {
            // Do not pull a swinging foot back to the floor.
            auto gap = base.z - hit.point.z - rig_.ankleHeight;
            weight = goals.footWeight * std::clamp(1.f - std::max(0.f, gap - .025f) / .08f, 0.f, 1.f);
            if (weight > 0)
            {
                plant_.position = hit.point + hit.normal * rig_.ankleHeight;
                plant_.normal = hit.normal;
                plant_.pole = base + goals.forward;
            }
        }
        plant_.weight = blend(plant_.weight, weight);
    }
    if (reach_.weight > 0 && !pose_.Solve(hand_, reach_))
        return false;
    if (plant_.weight > 0 && !pose_.Solve(foot_, plant_))
        return false;
    hand_.weight = reach_.weight;
    foot_.weight = plant_.weight;
    return true;
}

const std::vector<Matrix4f>& HumanoidPose::Matrices(const Animation::AnimationBlender& base) const
{
    return reach_.weight > 0 || plant_.weight > 0 ? pose_.Matrices() : base.JointMatrices();
}

Json HumanoidPose::Capture() const
{
    return {{"hand", hand_.Capture()}, {"foot", foot_.Capture()},     {"target", V(reach_.position)},
            {"elbow", V(reach_.pole)}, {"plant", V(plant_.position)}, {"normal", V(plant_.normal)},
            {"knee", V(plant_.pole)}};
}

bool HumanoidPose::Restore(const Json& state, std::string& error)
try
{
    Limb hand = hand_, foot = foot_;
    if (!hand.Restore(state.at("hand"), error) || !foot.Restore(state.at("foot"), error))
        return false;
    auto reach = reach_, plant = plant_;
    reach.position = Vec(state.at("target"));
    reach.pole = Vec(state.at("elbow"));
    plant.position = Vec(state.at("plant"));
    plant.normal = Vec(state.at("normal"));
    plant.pole = Vec(state.at("knee"));
    reach.weight = hand.weight;
    plant.weight = foot.weight;
    hand_ = hand;
    foot_ = foot;
    reach_ = reach;
    plant_ = plant;
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}
} // namespace Aurora::Motion
