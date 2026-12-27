#include "CharacterLocomotion.h"

#include <algorithm>
#include <cctype>

namespace CharacterSample
{
namespace
{

std::string ToLower(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

const Aurora::Animation::NamedAnimationClip* FindClipByKeywords(
    const std::vector<Aurora::Animation::NamedAnimationClip>& clips,
    std::initializer_list<const char*> exactOrPreferred,
    std::initializer_list<const char*> fallbackTokens)
{
    for (const char* kw : exactOrPreferred)
    {
        for (const auto& c : clips)
        {
            if (ToLower(c.name) == kw)
                return &c;
        }
    }
    for (const char* kw : fallbackTokens)
    {
        for (const auto& c : clips)
        {
            const std::string lower = ToLower(c.name);
            if (lower.find(kw) != std::string::npos)
                return &c;
        }
    }
    return nullptr;
}

std::shared_ptr<const Aurora::Animation::AnimationClip> MakeStaticPoseClip(
    const std::shared_ptr<const Aurora::Animation::Skeleton>& skeleton)
{
    if (!skeleton)
        return {};
    std::vector<Aurora::Animation::JointTrack> tracks(skeleton->Joints().size());
    std::string ignored;
    return Aurora::Animation::AnimationClip::Create(skeleton, 0.0, std::move(tracks), ignored);
}

} // namespace

const char* LocomotionStateName(LocomotionState state)
{
    switch (state)
    {
    case LocomotionState::Idle: return "Idle";
    case LocomotionState::Walk: return "Walk";
    case LocomotionState::Run: return "Run";
    case LocomotionState::JumpStart: return "JumpStart";
    case LocomotionState::JumpLoop: return "JumpLoop";
    case LocomotionState::JumpLand: return "JumpLand";
    }
    return "Unknown";
}

void CharacterLocomotion::BindClips(const std::vector<Aurora::Animation::NamedAnimationClip>& clips,
    const std::shared_ptr<const Aurora::Animation::Skeleton>& fallbackSkeleton)
{
    clips_ = {};
    auto bind = [&](std::shared_ptr<const Aurora::Animation::AnimationClip>& dst, std::string& dstName,
        std::initializer_list<const char*> preferred, std::initializer_list<const char*> fallback)
    {
        if (const auto* found = FindClipByKeywords(clips, preferred, fallback))
        {
            dst = found->clip;
            dstName = found->name;
        }
    };

    bind(clips_.idle, clips_.idleName, {"idle", "standing_idle", "standing"}, {"idle", "stand"});
    bind(clips_.walk, clips_.walkName, {"walk", "walking"}, {"walk"});
    bind(clips_.run, clips_.runName, {"run", "running", "jog"}, {"run", "sprint", "jog"});
    bind(clips_.jumpStart, clips_.jumpStartName, {"jump", "jump_start"}, {"jump"});
    bind(clips_.jumpLoop, clips_.jumpLoopName, {"jump_idle", "falling_idle", "fall", "air"}, {"jump_idle", "falling", "fall", "air"});
    bind(clips_.jumpLand, clips_.jumpLandName, {"jump_land", "land"}, {"land"});

    // Fallbacks so every state always has a valid clip
    if (!clips_.idle)
    {
        if (!clips.empty())
        {
            clips_.idle = clips.front().clip;
            clips_.idleName = clips.front().name;
        }
        else
        {
            clips_.idle = MakeStaticPoseClip(fallbackSkeleton);
            clips_.idleName = "RestPose";
        }
    }
    if (!clips_.walk) { clips_.walk = clips_.idle; clips_.walkName = clips_.idleName; }
    if (!clips_.run) { clips_.run = clips_.walk; clips_.runName = clips_.walkName; }
    if (!clips_.jumpStart) { clips_.jumpStart = clips_.run; clips_.jumpStartName = clips_.runName; }
    if (!clips_.jumpLoop) { clips_.jumpLoop = clips_.jumpStart; clips_.jumpLoopName = clips_.jumpStartName; }
    if (!clips_.jumpLand) { clips_.jumpLand = clips_.idle; clips_.jumpLandName = clips_.idleName; }

    Reset();
}

static Aurora::Animation::ClipTable ClipKeys(const LocomotionClips& c)
{
    return {{"idle", c.idle}, {"walk", c.walk}, {"run", c.run},
        {"start", c.jumpStart}, {"jump", c.jumpLoop}, {"land", c.jumpLand}};
}

nlohmann::json CharacterLocomotion::Capture() const
{
    return {{"state", static_cast<int>(state_)},
        {"blend", Aurora::Animation::BlendCheckpoint::Save(blender_, ClipKeys(clips_))}};
}

bool CharacterLocomotion::Restore(const nlohmann::json& data, std::string& error)
{
    int state = data.value("state", -1);
    if (state < 0 || state > static_cast<int>(LocomotionState::JumpLand))
    {
        error = "Invalid locomotion state";
        return false;
    }
    if (!Aurora::Animation::BlendCheckpoint::Restore(blender_, ClipKeys(clips_), data.at("blend"), error))
        return false;
    state_ = static_cast<LocomotionState>(state);
    return true;
}

void CharacterLocomotion::Reset()
{
    state_ = LocomotionState::Idle;
    if (clips_.idle)
        blender_.Play(clips_.idle, Aurora::Animation::PlaybackMode::Loop, 1.0f);
}

void CharacterLocomotion::EnterState(LocomotionState nextState, float speed, double fadeDuration)
{
    std::shared_ptr<const Aurora::Animation::AnimationClip> targetClip;
    Aurora::Animation::PlaybackMode mode = Aurora::Animation::PlaybackMode::Loop;
    switch (nextState)
    {
    case LocomotionState::Idle:
        targetClip = clips_.idle;
        mode = Aurora::Animation::PlaybackMode::Loop;
        break;
    case LocomotionState::Walk:
        targetClip = clips_.walk;
        mode = Aurora::Animation::PlaybackMode::Loop;
        break;
    case LocomotionState::Run:
        targetClip = clips_.run;
        mode = Aurora::Animation::PlaybackMode::Loop;
        break;
    case LocomotionState::JumpStart:
        targetClip = clips_.jumpStart;
        mode = Aurora::Animation::PlaybackMode::Once;
        break;
    case LocomotionState::JumpLoop:
        targetClip = clips_.jumpLoop;
        mode = Aurora::Animation::PlaybackMode::Loop;
        break;
    case LocomotionState::JumpLand:
        targetClip = clips_.jumpLand;
        mode = Aurora::Animation::PlaybackMode::Once;
        break;
    }
    state_ = nextState;
    if (targetClip)
        blender_.CrossFade(std::move(targetClip), mode, fadeDuration, speed);
}

void CharacterLocomotion::Update(const Aurora::CharacterController& controller, float dt)
{
    const float hSpeed = controller.HorizontalSpeed();

    if (controller.JustJumped())
    {
        EnterState(LocomotionState::JumpStart, 1.0f, 0.08);
    }
    else if (!controller.IsGrounded())
    {
        if (state_ == LocomotionState::JumpStart)
        {
            if (blender_.CurrentFinished() || controller.Velocity().z < -1.2f)
                EnterState(LocomotionState::JumpLoop, 1.0f, 0.16);
        }
        else if (state_ != LocomotionState::JumpLoop)
        {
            EnterState(LocomotionState::JumpLoop, 1.0f, 0.14);
        }
    }
    else
    {
        if (controller.JustLanded())
        {
            if (hSpeed > 0.5f)
            {
                const LocomotionState moveState = hSpeed > (controller.config.walkSpeed + 0.9f)
                    ? LocomotionState::Run : LocomotionState::Walk;
                const float refSpeed = moveState == LocomotionState::Run
                    ? controller.config.runSpeed : controller.config.walkSpeed;
                EnterState(moveState, std::clamp(hSpeed / refSpeed, 0.7f, 1.4f), 0.12);
            }
            else if (clips_.jumpLand != clips_.idle)
            {
                EnterState(LocomotionState::JumpLand, 1.0f, 0.10);
            }
            else
            {
                EnterState(LocomotionState::Idle, 1.0f, 0.14);
            }
        }
        else if (state_ == LocomotionState::JumpLand && !blender_.CurrentFinished() && hSpeed < 0.3f)
        {
            // Keep playing brief landing recovery until finished or movement starts
        }
        else
        {
            LocomotionState desired = LocomotionState::Idle;
            float animSpeed = 1.0f;
            if (hSpeed > (controller.config.walkSpeed + 0.85f))
            {
                desired = LocomotionState::Run;
                animSpeed = std::clamp(hSpeed / controller.config.runSpeed, 0.75f, 1.35f);
            }
            else if (hSpeed > 0.25f)
            {
                desired = LocomotionState::Walk;
                animSpeed = std::clamp(hSpeed / controller.config.walkSpeed, 0.65f, 1.4f);
            }

            if (state_ != desired)
            {
                const double fade = (state_ == LocomotionState::JumpStart || state_ == LocomotionState::JumpLoop)
                    ? 0.14 : 0.20;
                EnterState(desired, animSpeed, fade);
            }
            else
            {
                blender_.SetSpeed(animSpeed);
            }
        }
    }

    blender_.Update(dt);
}

} // namespace CharacterSample
