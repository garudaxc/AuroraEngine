#include "Motion/MotionPose.h"
#include "Motion/MotionDetail.h"
#include <algorithm>

namespace Aurora::Motion
{
namespace
{
Vector3f Orthogonal(const Vector3f& axis)
{
    return Unit(axis.Cross(std::abs(axis.z) < .8f ? Vector3f::UNIT_Z : Vector3f::UNIT_X), Vector3f::UNIT_Y);
}
} // namespace

Quaternionf Product(const Quaternionf& a, const Quaternionf& b)
{
    Quaternionf q;
    QuaternionMultiply(q, a, b);
    q.Normalize();
    return q;
}

Quaternionf FromTo(const Vector3f& from, const Vector3f& to)
{
    auto a = Unit(from, Vector3f::ZERO), b = Unit(to, Vector3f::ZERO);
    const auto axis = a.Cross(b);
    const float d = std::clamp(a.Dot(b), -1.f, 1.f);
    if (axis.LengthSQ() < 1.e-12f)
        return d < 0 ? Quaternionf(Orthogonal(a), Mathf::PI) : Quaternionf::IDENTITY;
    return Quaternionf(Unit(axis, Vector3f::UNIT_Z), std::atan2(axis.Length(), d));
}

Quaternionf BlendRotation(const Quaternionf& a, const Quaternionf& b, float weight)
{
    const float t = std::clamp(weight, 0.f, 1.f);
    const float dot = DotProduct(a, b);
    float x = 1 - t, y = t;
    if (std::abs(dot) < .9995f)
    {
        const float angle = std::acos(std::abs(dot));
        x = std::sin((1 - t) * angle) / std::sin(angle);
        y = std::sin(t * angle) / std::sin(angle);
    }
    if (dot < 0)
        y = -y;
    Quaternionf q(x * a.w + y * b.w, x * a.x + y * b.x, x * a.y + y * b.y, x * a.z + y * b.z);
    q.Normalize();
    return q;
}

Quaternionf Aim(const Quaternionf& neutral, const Vector3f& direction, float yawLimit, float pitchLimit, float weight,
                AimState& state)
{
    const auto v = neutral.Inverse().Transform(direction);
    const float horizontal = std::hypot(v.x, v.y);
    state.degenerate = horizontal < 1.e-6f;
    state.limited = false;
    if (!(v.LengthSQ() > 1.e-12f))
        return neutral;
    const float yaw = state.degenerate ? state.yaw : std::atan2(-v.x, v.y) * Deg;
    const float pitch = std::atan2(v.z, horizontal) * Deg;
    state.yaw = std::clamp(yaw, -std::abs(yawLimit), std::abs(yawLimit));
    state.pitch = std::clamp(pitch, -std::abs(pitchLimit), std::abs(pitchLimit));
    state.limited = state.yaw != yaw || state.pitch != pitch;
    const auto delta =
        Product(Quaternionf(Vector3f::UNIT_Z, state.yaw * Rad), Quaternionf(Vector3f::UNIT_X, state.pitch * Rad));
    return BlendRotation(neutral, Product(neutral, delta), weight);
}

bool TwoBone(const Vector3f& root, const Vector3f& goal, const Vector3f& pole, float a, float b, const Vector3f& last,
             Reach& result)
{
    const auto delta = goal - root;
    if (!(std::min(a, b) > 1.e-6f) || !std::isfinite(a + b + delta.LengthSQ() + pole.LengthSQ()))
        return false;
    const float distance = delta.Length();
    const float eps = std::min(a, b) * 1.e-5f;
    const float r = std::clamp(distance, std::abs(a - b) + eps, a + b - eps);
    const auto axis = Unit(delta, Orthogonal(Unit(last, Vector3f::UNIT_X)));
    auto projected = [&](Vector3f direction) { return direction - axis * axis.Dot(direction); };
    const auto poleBend = projected(pole - root);
    result.limited = distance != r;
    result.fallback = poleBend.LengthSQ() < 1.e-10f || distance < eps;
    result.bend = Unit(result.fallback ? projected(last) : poleBend, Orthogonal(axis));
    const float along = (r * r + (a - b) * (a + b)) / (2 * r);
    result.middle = root + axis * along + result.bend * std::sqrt(std::max(0.f, a * a - along * along));
    result.end = root + axis * r;
    return true;
}

bool Limb::Bind(const Animation::Skeleton& skeleton, const std::array<std::string, 3>& names, std::string& error)
{
    const auto& bones = skeleton.Joints();
    for (size_t k = 0; k < 3; ++k)
    {
        size_t found = bones.size();
        for (size_t n = 0; n < bones.size(); ++n)
        {
            if (k && bones[n].parent != int(joints[k - 1]))
                continue;
            auto path = bones[n].name;
            if (names[k].find('/') != std::string::npos)
                for (int p = bones[n].parent; p >= 0; p = bones[p].parent)
                    path = bones[p].name + "/" + path;
            if (path != names[k])
                continue;
            if (found != bones.size())
            {
                error = "ambiguous bone: " + names[k];
                return false;
            }
            found = n;
        }
        if (found == bones.size() || (k && bones[found].rest.translation.LengthSQ() <= 1.e-12f))
        {
            error = "missing, disconnected or zero-length limb: " + names[k];
            return false;
        }
        joints[k] = found;
    }
    bend = Vector3f::ZERO;
    weight = 0;
    return true;
}

Json Limb::Capture() const { return {{"joints", joints}, {"bend", V(bend)}, {"weight", weight}}; }

bool Limb::Restore(const Json& j, std::string& error)
try
{
    Require(j.at("joints") == Json(joints), "limb mapping changed");
    auto next = Vec(j.at("bend"));
    weight = Scalar(j.at("weight"), "weight", 0, 1);
    bend = next;
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

bool SkeletonPose::Begin(const Animation::Skeleton& skeleton, const Matrix4f& world,
                         const std::vector<Animation::LocalTransform>& source)
{
    skeleton_ = &skeleton;
    world_ = world;
    pose_ = source;
    return Animation::LocalToSkeleton(skeleton, pose_, matrices_);
}

Vector3f SkeletonPose::Position(size_t joint) const
{
    Matrix4f m;
    MatrixMultiply(m, matrices_.at(joint), world_);
    return {m._41, m._42, m._43};
}

Quaternionf SkeletonPose::Rotation(int joint) const
{
    Matrix4f m = world_;
    if (joint >= 0)
        MatrixMultiply(m, matrices_[joint], world_);
    return Transform::FromMatrix(m).GetRotation();
}

void SkeletonPose::Turn(size_t joint, const Quaternionf& delta)
{
    auto parent = Rotation(skeleton_->Joints()[joint].parent);
    auto& q = pose_[joint].rotation;
    q = Product(Product(Product(parent.Inverse(), delta), parent), q);
    Animation::LocalToSkeleton(*skeleton_, pose_, matrices_);
}

bool SkeletonPose::Solve(Limb& limb, const LimbTarget& target)
{
    auto [a, b, c] = limb.joints;
    if (!skeleton_ || a >= pose_.size() || b >= pose_.size() || c >= pose_.size() ||
        skeleton_->Joints()[b].parent != int(a) || skeleton_->Joints()[c].parent != int(b) ||
        !std::isfinite(target.weight))
        return false;
    auto root = Position(a), middle = Position(b), end = Position(c);
    float upper = (middle - root).Length(), lower = (end - middle).Length();
    Reach result;
    if (!TwoBone(root, target.position, target.pole, upper, lower, limb.bend, result))
        return false;
    limb.limited = result.limited;
    limb.fallback = result.fallback;
    limb.weight = std::clamp(target.weight, 0.f, 1.f);
    if (limb.weight > 0)
    {
        limb.bend = result.bend;
        auto qa = pose_[a].rotation, qb = pose_[b].rotation, qc = pose_[c].rotation;
        Turn(a, FromTo(middle - root, result.middle - root));
        Turn(b, FromTo(Position(c) - Position(b), result.end - Position(b)));
        if (target.normal.LengthSQ() > 1.e-10f)
            Turn(c, FromTo(Rotation(int(c)).Transform(target.localUp), target.normal));
        if (limb.weight < 1)
        {
            pose_[a].rotation = BlendRotation(qa, pose_[a].rotation, limb.weight);
            pose_[b].rotation = BlendRotation(qb, pose_[b].rotation, limb.weight);
            pose_[c].rotation = BlendRotation(qc, pose_[c].rotation, limb.weight);
            Animation::LocalToSkeleton(*skeleton_, pose_, matrices_);
        }
    }
    limb.actual = Position(c);
    limb.residual = (limb.actual - target.position).Length();
    limb.relativeError = limb.residual / (upper + lower);
    return std::isfinite(limb.relativeError);
}
} // namespace Aurora::Motion
