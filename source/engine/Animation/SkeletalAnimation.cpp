#include "Animation/SkeletalAnimation.h"
#include "Core/Profiler.h"
#include "Math/MathFunction.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Aurora::Animation
{
namespace
{

bool FiniteVector(const Vector3f& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

bool NormalizeRotation(Quaternionf& value)
{
    const double length = std::hypot(std::hypot(value.w, value.x), std::hypot(value.y, value.z));
    if (!std::isfinite(length) || length == 0.0)
        return false;
    value.Set(static_cast<float>(value.w / length), static_cast<float>(value.x / length),
        static_cast<float>(value.y / length), static_cast<float>(value.z / length));
    return true;
}

template<class Value, class Validate>
bool ValidKeys(std::vector<Key<Value>>& keys, double duration, Validate validate)
{
    double previous = -1.0;
    for (auto& key : keys)
    {
        if (!std::isfinite(key.seconds) || key.seconds < 0.0 || key.seconds <= previous ||
            key.seconds > duration || !validate(key.value))
            return false;
        previous = key.seconds;
    }
    return true;
}

Vector3f Blend(const Vector3f& a, const Vector3f& b, float amount)
{
    return a * (1.0f - amount) + b * amount;
}

Quaternionf Blend(const Quaternionf& a, const Quaternionf& b, float amount)
{
    Quaternionf result;
    QuaternionSlerp(result, a, b, amount);
    result.Normalize();
    return result;
}

template<class Value>
Value Sample(const std::vector<Key<Value>>& keys, double time, const Value& rest)
{
    if (keys.empty())
        return rest;
    if (time <= keys.front().seconds)
        return keys.front().value;
    if (time >= keys.back().seconds)
        return keys.back().value;

    const auto right = std::upper_bound(keys.begin(), keys.end(), time,
        [](double value, const Key<Value>& key) { return value < key.seconds; });
    const auto& left = *(right - 1);
    return Blend(left.value, right->value,
        static_cast<float>((time - left.seconds) / (right->seconds - left.seconds)));
}

} // namespace

Skeleton::Skeleton(std::vector<Joint> joints) : joints_(std::move(joints)) {}

std::shared_ptr<const Skeleton> Skeleton::Create(std::vector<Joint> joints, std::string& error)
{
    if (joints.empty())
    {
        error = "skeleton has no joints";
        return {};
    }
    for (std::size_t i = 0; i < joints.size(); ++i)
    {
        auto& joint = joints[i];
        if (joint.parent < -1 || (joint.parent >= 0 && static_cast<std::size_t>(joint.parent) >= i) ||
            !FiniteVector(joint.rest.translation) || !FiniteVector(joint.rest.scale) ||
            !NormalizeRotation(joint.rest.rotation))
        {
            error = "invalid skeleton joint " + std::to_string(i);
            return {};
        }
    }
    return std::shared_ptr<const Skeleton>(new Skeleton(std::move(joints)));
}

AnimationClip::AnimationClip(std::shared_ptr<const Skeleton> skeleton, double duration,
    std::vector<JointTrack> tracks)
    : skeleton_(std::move(skeleton)), duration_(duration), tracks_(std::move(tracks)) {}

std::shared_ptr<const AnimationClip> AnimationClip::Create(std::shared_ptr<const Skeleton> skeleton,
    double duration, std::vector<JointTrack> tracks, std::string& error)
{
    if (!skeleton || tracks.size() != skeleton->Joints().size() || !std::isfinite(duration) || duration < 0.0)
    {
        error = "invalid clip skeleton, duration, or track count";
        return {};
    }
    for (std::size_t i = 0; i < tracks.size(); ++i)
    {
        auto& track = tracks[i];
        if (!ValidKeys(track.translations, duration, FiniteVector) ||
            !ValidKeys(track.rotations, duration, NormalizeRotation) ||
            !ValidKeys(track.scales, duration, FiniteVector))
        {
            error = "invalid keyframes in track " + std::to_string(i);
            return {};
        }
    }
    return std::shared_ptr<const AnimationClip>(new AnimationClip(std::move(skeleton), duration, std::move(tracks)));
}

SkinBinding::SkinBinding(std::shared_ptr<const Skeleton> skeleton, std::vector<SkinJoint> joints)
    : skeleton_(std::move(skeleton)), joints_(std::move(joints)) {}

std::shared_ptr<const SkinBinding> SkinBinding::Create(std::shared_ptr<const Skeleton> skeleton,
    std::vector<SkinJoint> joints, std::string& error)
{
    if (!skeleton || joints.empty())
    {
        error = "invalid skin binding";
        return {};
    }
    for (const auto& joint : joints)
    {
        const auto& matrix = joint.meshBindToJoint;
        if (joint.joint >= skeleton->Joints().size() || matrix._14 != 0.0f || matrix._24 != 0.0f ||
            matrix._34 != 0.0f || matrix._44 != 1.0f ||
            !std::all_of(matrix.m, matrix.m + 16, [](float value) { return std::isfinite(value); }))
        {
            error = "invalid skin joint or inverse bind matrix";
            return {};
        }
    }
    return std::shared_ptr<const SkinBinding>(new SkinBinding(std::move(skeleton), std::move(joints)));
}

bool SamplePose(const AnimationClip& clip, double seconds, std::vector<LocalTransform>& output)
{
    if (!std::isfinite(seconds))
        return false;
    const double time = std::clamp(seconds, 0.0, clip.Duration());
    output.resize(clip.Tracks().size());
    for (std::size_t i = 0; i < output.size(); ++i)
    {
        const auto& track = clip.Tracks()[i];
        const auto& rest = clip.Target()->Joints()[i].rest;
        output[i] = {Sample(track.translations, time, rest.translation),
            Sample(track.rotations, time, rest.rotation), Sample(track.scales, time, rest.scale)};
    }
    return true;
}

bool BlendPoses(const std::vector<LocalTransform>& from, const std::vector<LocalTransform>& to,
    float weight, std::vector<LocalTransform>& output)
{
    if (from.size() != to.size() || !std::isfinite(weight))
        return false;
    const float w = std::clamp(weight, 0.0f, 1.0f);
    output.resize(from.size());
    for (std::size_t i = 0; i < from.size(); ++i)
    {
        output[i].translation = Blend(from[i].translation, to[i].translation, w);
        output[i].rotation = Blend(from[i].rotation, to[i].rotation, w);
        output[i].scale = Blend(from[i].scale, to[i].scale, w);
    }
    return true;
}

bool LocalToSkeleton(const Skeleton& skeleton, const std::vector<LocalTransform>& local,
    std::vector<Matrix4f>& output)
{
    if (skeleton.Joints().size() != local.size())
        return false;
    output.resize(local.size());
    for (std::size_t i = 0; i < local.size(); ++i)
    {
        Matrix4f scale, rotationTranslation, joint;
        MatrixScale(scale, local[i].scale);
        MatrixTransform(rotationTranslation, local[i].rotation, local[i].translation);
        MatrixMultiply(joint, scale, rotationTranslation);
        const auto parent = skeleton.Joints()[i].parent;
        if (parent < 0)
            output[i] = joint;
        else
            MatrixMultiply(output[i], joint, output[parent]);
    }
    return true;
}

bool BuildSkinMatrices(const SkinBinding& binding, const Skeleton& skeleton,
    const std::vector<Matrix4f>& jointToSkeleton, std::vector<Matrix4f>& output)
{
    if (binding.Target().get() != &skeleton || jointToSkeleton.size() != skeleton.Joints().size() ||
        &jointToSkeleton == &output)
        return false;
    output.resize(binding.Joints().size());
    for (std::size_t i = 0; i < output.size(); ++i)
    {
        const auto& slot = binding.Joints()[i];
        MatrixMultiply(output[i], slot.meshBindToJoint, jointToSkeleton[slot.joint]);
    }
    return true;
}

bool AnimationPlayer::Play(std::shared_ptr<const AnimationClip> clip, PlaybackMode mode)
{
    if (!clip)
        return false;
    clip_ = std::move(clip);
    time_ = 0.0;
    SetMode(mode);
    Evaluate();
    return true;
}

void AnimationPlayer::SetMode(PlaybackMode mode)
{
    mode_ = mode;
    finished_ = clip_ && mode == PlaybackMode::Once && time_ >= clip_->Duration();
}

bool AnimationPlayer::Seek(double seconds)
{
    if (!clip_ || !std::isfinite(seconds))
        return false;
    time_ = std::clamp(seconds, 0.0, clip_->Duration());
    SetMode(mode_);
    Evaluate();
    return true;
}

bool AnimationPlayer::Update(double seconds)
{
    if (!clip_ || !std::isfinite(seconds) || seconds < 0.0)
        return false;
    if (seconds == 0.0 || finished_ || clip_->Duration() == 0.0)
        return true;
    const double duration = clip_->Duration();
    if (mode_ == PlaybackMode::Loop)
    {
        const double elapsed = std::fmod(seconds, duration);
        const double remaining = duration - time_;
        time_ = elapsed >= remaining ? elapsed - remaining : time_ + elapsed;
        if (time_ >= duration)
            time_ = 0.0;
    }
    else
    {
        const double remaining = duration - time_;
        time_ = seconds >= remaining ? duration : time_ + seconds;
        finished_ = time_ >= duration;
    }
    Evaluate();
    return true;
}

void AnimationPlayer::Evaluate()
{
    GA_PROFILE_SCOPE_CAT("AnimationPlayer::Evaluate", ProfileCategory::Animation);
    SamplePose(*clip_, time_, local_);
    LocalToSkeleton(*clip_->Target(), local_, matrices_);
}

bool AnimationBlender::Play(std::shared_ptr<const AnimationClip> clip, PlaybackMode mode, float speed)
{
    if (!clip || !std::isfinite(speed) || speed < 0.0f)
        return false;
    if (!current_.Play(std::move(clip), mode))
        return false;
    previous_ = {};
    snapshotPose_.clear();
    hasSnapshot_ = false;
    transitioning_ = false;
    fadeElapsed_ = 0.0;
    fadeDuration_ = 0.0;
    currentSpeed_ = speed;
    previousSpeed_ = 1.0f;
    Evaluate();
    return true;
}

bool AnimationBlender::CrossFade(std::shared_ptr<const AnimationClip> clip, PlaybackMode mode,
    double fadeDurationSeconds, float speed)
{
    if (!clip || !std::isfinite(fadeDurationSeconds) || fadeDurationSeconds < 0.0 ||
        !std::isfinite(speed) || speed < 0.0f)
        return false;
    if (!current_.Clip() || fadeDurationSeconds <= 1e-6 ||
        current_.Clip()->Target().get() != clip->Target().get())
    {
        return Play(std::move(clip), mode, speed);
    }
    if (current_.Clip().get() == clip.get())
    {
        current_.SetMode(mode);
        currentSpeed_ = speed;
        return true;
    }

    if (transitioning_ && local_.size() == clip->Target()->Joints().size())
    {
        snapshotPose_ = local_;
        hasSnapshot_ = true;
    }
    else
    {
        previous_ = current_;
        previousSpeed_ = currentSpeed_;
        hasSnapshot_ = false;
    }
    if (!current_.Play(std::move(clip), mode))
        return false;
    currentSpeed_ = speed;
    transitioning_ = true;
    fadeElapsed_ = 0.0;
    fadeDuration_ = fadeDurationSeconds;
    Evaluate();
    return true;
}

bool AnimationBlender::Update(double deltaSeconds)
{
    if (!current_.Clip() || !std::isfinite(deltaSeconds) || deltaSeconds < 0.0)
        return false;
    if (!current_.Update(deltaSeconds * currentSpeed_))
        return false;
    if (transitioning_)
    {
        if (!hasSnapshot_ && previous_.Clip())
            previous_.Update(deltaSeconds * previousSpeed_);
        fadeElapsed_ += deltaSeconds;
        if (fadeElapsed_ >= fadeDuration_)
        {
            transitioning_ = false;
            hasSnapshot_ = false;
            previous_ = {};
        }
    }
    Evaluate();
    return true;
}

void AnimationBlender::SetSpeed(float speed)
{
    if (std::isfinite(speed) && speed >= 0.0f)
        currentSpeed_ = speed;
}

void AnimationBlender::SetMode(PlaybackMode mode)
{
    current_.SetMode(mode);
}

void AnimationBlender::Evaluate()
{
    if (!current_.Clip())
        return;
    if (!transitioning_)
    {
        local_ = current_.LocalPose();
        matrices_ = current_.JointMatrices();
        return;
    }
    const double t = std::clamp(fadeElapsed_ / fadeDuration_, 0.0, 1.0);
    const float smooth = static_cast<float>(t * t * (3.0 - 2.0 * t));
    const auto& fromPose = hasSnapshot_ ? snapshotPose_ : previous_.LocalPose();
    if (BlendPoses(fromPose, current_.LocalPose(), smooth, local_))
        LocalToSkeleton(*current_.Clip()->Target(), local_, matrices_);
    else
    {
        local_ = current_.LocalPose();
        matrices_ = current_.JointMatrices();
    }
}

} // namespace Aurora::Animation
