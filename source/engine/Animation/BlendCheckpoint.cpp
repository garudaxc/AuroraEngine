#include "Animation/BlendCheckpoint.h"
#include <cmath>
#include <stdexcept>

namespace Aurora::Animation
{
using Json = nlohmann::json;
Json BlendCheckpoint::Save(const AnimationBlender& b, const ClipTable& table)
{
    auto player = [&](const AnimationPlayer& p) -> Json
    {
        if (!p.clip_)
            return nullptr;
        for (const auto& [key, clip] : table)
            if (clip == p.clip_)
                return {{"key", key},
                        {"duration", clip->Duration()},
                        {"time", p.time_},
                        {"loop", p.mode_ == PlaybackMode::Loop},
                        {"finished", p.finished_}};
        throw std::invalid_argument("clip is missing from the checkpoint table");
    };
    Json snapshot = Json::array();
    if (b.hasSnapshot_)
        for (auto& joint : b.snapshotPose_)
        {
            const auto& t = joint.translation;
            const auto& q = joint.rotation;
            const auto& s = joint.scale;
            snapshot.push_back({t.x, t.y, t.z, q.w, q.x, q.y, q.z, s.x, s.y, s.z});
        }
    return {{"version", 1},
            {"current", player(b.current_)},
            {"previous", player(b.previous_)},
            {"speed", b.currentSpeed_},
            {"previous_speed", b.previousSpeed_},
            {"elapsed", b.fadeElapsed_},
            {"duration", b.fadeDuration_},
            {"transitioning", b.transitioning_},
            {"snapshot", snapshot}};
}

bool BlendCheckpoint::Restore(AnimationBlender& blender, const ClipTable& table, const Json& state, std::string& error)
try
{
    AnimationBlender b;
    auto check = [](bool ok)
    {
        if (!ok)
            throw std::invalid_argument("incompatible animation checkpoint");
    };
    auto load = [&](AnimationPlayer& p, const Json& j)
    {
        if (j.is_null())
            return;
        auto clip = table.at(j.at("key").get<std::string>());
        check(clip && clip->Duration() == j.at("duration").get<double>());
        check(p.Play(clip, j.at("loop").get<bool>() ? PlaybackMode::Loop : PlaybackMode::Once));
        double t = j.at("time");
        check(t >= 0 && t <= clip->Duration() && p.Seek(t));
        p.finished_ = j.at("finished");
    };
    check(state.at("version") == 1);
    load(b.current_, state.at("current"));
    load(b.previous_, state.at("previous"));
    b.currentSpeed_ = state.at("speed");
    b.previousSpeed_ = state.at("previous_speed");
    b.fadeElapsed_ = state.at("elapsed");
    b.fadeDuration_ = state.at("duration");
    b.transitioning_ = state.at("transitioning");
    check(b.currentSpeed_ >= 0 && b.previousSpeed_ >= 0 && b.fadeElapsed_ >= 0 &&
          std::isfinite(b.currentSpeed_ + b.previousSpeed_ + b.fadeElapsed_ + b.fadeDuration_));
    for (auto& j : state.at("snapshot"))
    {
        auto v = j.get<std::array<float, 10>>();
        for (float f : v)
            check(std::isfinite(f));
        b.snapshotPose_.push_back({{v[0], v[1], v[2]}, {v[3], v[4], v[5], v[6]}, {v[7], v[8], v[9]}});
    }
    b.hasSnapshot_ = !b.snapshotPose_.empty();
    if (b.transitioning_)
    {
        check(b.current_.Clip() && b.fadeDuration_ > b.fadeElapsed_);
        if (b.hasSnapshot_)
            check(b.snapshotPose_.size() == b.current_.LocalPose().size());
        else
            check(b.previous_.Clip() && b.previous_.Clip()->Target() == b.current_.Clip()->Target());
    }
    b.Evaluate();
    blender = std::move(b);
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}
} // namespace Aurora::Animation
