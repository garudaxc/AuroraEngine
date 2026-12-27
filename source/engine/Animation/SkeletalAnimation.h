#pragma once

#include "Math/Matrix.h"

#include <memory>
#include <string>
#include <vector>

namespace Aurora::Animation
{

struct LocalTransform
{
    Vector3f translation{0.0f, 0.0f, 0.0f};
    Quaternionf rotation{1.0f, 0.0f, 0.0f, 0.0f};
    Vector3f scale{1.0f, 1.0f, 1.0f};
};

struct Joint
{
    int parent = -1;
    std::string name;
    LocalTransform rest;
};

class Skeleton
{
public:
    static std::shared_ptr<const Skeleton> Create(std::vector<Joint> joints, std::string& error);
    const std::vector<Joint>& Joints() const { return joints_; }

private:
    explicit Skeleton(std::vector<Joint> joints);
    std::vector<Joint> joints_;
};

template<class Value>
struct Key
{
    double seconds;
    Value value;
};

struct JointTrack
{
    std::vector<Key<Vector3f>> translations;
    std::vector<Key<Quaternionf>> rotations;
    std::vector<Key<Vector3f>> scales;
};

class AnimationClip
{
public:
    static std::shared_ptr<const AnimationClip> Create(std::shared_ptr<const Skeleton> skeleton,
        double duration, std::vector<JointTrack> tracks, std::string& error);
    const std::shared_ptr<const Skeleton>& Target() const { return skeleton_; }
    double Duration() const { return duration_; }
    const std::vector<JointTrack>& Tracks() const { return tracks_; }

private:
    AnimationClip(std::shared_ptr<const Skeleton> skeleton, double duration, std::vector<JointTrack> tracks);
    std::shared_ptr<const Skeleton> skeleton_;
    double duration_;
    std::vector<JointTrack> tracks_;
};

struct SkinJoint
{
    std::size_t joint;
    // Takes a mesh-local bind vertex to this joint's local space.
    Matrix4f meshBindToJoint;
};

class SkinBinding
{
public:
    static std::shared_ptr<const SkinBinding> Create(std::shared_ptr<const Skeleton> skeleton,
        std::vector<SkinJoint> joints, std::string& error);
    const std::shared_ptr<const Skeleton>& Target() const { return skeleton_; }
    const std::vector<SkinJoint>& Joints() const { return joints_; }

private:
    SkinBinding(std::shared_ptr<const Skeleton> skeleton, std::vector<SkinJoint> joints);
    std::shared_ptr<const Skeleton> skeleton_;
    std::vector<SkinJoint> joints_;
};

bool SamplePose(const AnimationClip& clip, double seconds, std::vector<LocalTransform>& output);
bool BlendPoses(const std::vector<LocalTransform>& from, const std::vector<LocalTransform>& to,
    float weight, std::vector<LocalTransform>& output);
bool LocalToSkeleton(const Skeleton& skeleton, const std::vector<LocalTransform>& local,
    std::vector<Matrix4f>& output);
bool BuildSkinMatrices(const SkinBinding& binding, const Skeleton& skeleton,
    const std::vector<Matrix4f>& jointToSkeleton, std::vector<Matrix4f>& output);

enum class PlaybackMode { Once, Loop };

class AnimationPlayer
{
public:
    bool Play(std::shared_ptr<const AnimationClip> clip, PlaybackMode mode);
    bool Seek(double seconds);
    bool Update(double seconds);
    void SetMode(PlaybackMode mode);
    double Time() const { return time_; }
    bool Finished() const { return finished_; }
    const std::shared_ptr<const AnimationClip>& Clip() const { return clip_; }
    const std::vector<LocalTransform>& LocalPose() const { return local_; }
    const std::vector<Matrix4f>& JointMatrices() const { return matrices_; }

private:
    friend struct BlendCheckpoint;
    void Evaluate();
    std::shared_ptr<const AnimationClip> clip_;
    PlaybackMode mode_ = PlaybackMode::Once;
    double time_ = 0.0;
    bool finished_ = false;
    std::vector<LocalTransform> local_;
    std::vector<Matrix4f> matrices_;
};

class AnimationBlender
{
public:
    bool Play(std::shared_ptr<const AnimationClip> clip, PlaybackMode mode, float speed = 1.0f);
    bool CrossFade(std::shared_ptr<const AnimationClip> clip, PlaybackMode mode,
        double fadeDurationSeconds, float speed = 1.0f);
    bool Update(double deltaSeconds);
    void SetSpeed(float speed);
    void SetMode(PlaybackMode mode);

    bool IsTransitioning() const { return transitioning_; }
    bool CurrentFinished() const { return current_.Finished(); }
    double CurrentTime() const { return current_.Time(); }
    const std::shared_ptr<const AnimationClip>& CurrentClip() const { return current_.Clip(); }
    const std::vector<LocalTransform>& LocalPose() const { return local_; }
    const std::vector<Matrix4f>& JointMatrices() const { return matrices_; }

private:
    friend struct BlendCheckpoint;
    void Evaluate();

    AnimationPlayer current_;
    AnimationPlayer previous_;
    std::vector<LocalTransform> snapshotPose_;
    bool hasSnapshot_ = false;
    bool transitioning_ = false;
    double fadeElapsed_ = 0.0;
    double fadeDuration_ = 0.0;
    float currentSpeed_ = 1.0f;
    float previousSpeed_ = 1.0f;
    std::vector<LocalTransform> local_;
    std::vector<Matrix4f> matrices_;
};

} // namespace Aurora::Animation
