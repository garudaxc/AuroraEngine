#pragma once
#include "Animation/SkeletalAnimation.h"
#include "Scene/Transform.h"
#include "tinygltf/json.hpp"
#include <array>

namespace Aurora::Motion
{
struct Reach
{
    Vector3f bend = Vector3f::ZERO, middle = Vector3f::ZERO, end = Vector3f::ZERO;
    bool limited = false, fallback = false;
};

// Inputs and outputs are in a common space. The pole is a point.
bool TwoBone(const Vector3f& root, const Vector3f& target, const Vector3f& pole, float upper, float lower,
             const Vector3f& lastBend, Reach& solution);
Quaternionf FromTo(const Vector3f& from, const Vector3f& to);
Quaternionf BlendRotation(const Quaternionf& a, const Quaternionf& b, float weight);
Quaternionf Product(const Quaternionf& a, const Quaternionf& b);

struct AimState
{
    float yaw = 0, pitch = 0;
    bool limited = false, degenerate = false;
};
// With +Y forward and +Z up, in the neutral joint's local frame. Angles are degrees.
Quaternionf Aim(const Quaternionf& neutral, const Vector3f& targetDirection, float yawLimit, float pitchLimit,
                float weight, AimState& state);

struct LimbTarget
{
    Vector3f position = Vector3f::ZERO, pole = Vector3f::ZERO;
    // Optional end-effector adjustment (e.g. from the rest foot sole to the ground normal).
    Vector3f normal = Vector3f::ZERO, localUp = Vector3f::UNIT_Z;
    float weight = 1;
};

struct Limb
{
    std::array<size_t, 3> joints{};
    Vector3f bend = Vector3f::ZERO, actual = Vector3f::ZERO;
    float residual = 0, relativeError = 0, weight = 0;
    bool limited = false, fallback = false;
    bool Bind(const Animation::Skeleton& skeleton, const std::array<std::string, 3>& names, std::string& error);
    nlohmann::json Capture() const;
    bool Restore(const nlohmann::json& state, std::string& error);
};

// Begin from the freshly sampled animation each tick. Consecutive disjoint
// Solve calls share the updated FK matrices. The source pose stays untouched.
class SkeletonPose
{
public:
    bool Begin(const Animation::Skeleton& skeleton, const Matrix4f& world,
               const std::vector<Animation::LocalTransform>& source);
    bool Solve(Limb& limb, const LimbTarget& target);
    Vector3f Position(size_t joint) const;
    const std::vector<Matrix4f>& Matrices() const { return matrices_; }
    const std::vector<Animation::LocalTransform>& LocalPose() const { return pose_; }

private:
    Quaternionf Rotation(int joint) const;
    void Turn(size_t joint, const Quaternionf& delta);
    const Animation::Skeleton* skeleton_ = nullptr;
    Matrix4f world_;
    std::vector<Animation::LocalTransform> pose_;
    std::vector<Matrix4f> matrices_;
};
} // namespace Aurora::Motion
