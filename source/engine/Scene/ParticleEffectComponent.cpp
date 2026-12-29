#include "Scene/SceneComponents.h"
#include "Scene/Scene.h"
#include "Scene/SceneNode.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Aurora
{
using nlohmann::json;
namespace
{
constexpr auto MaxTick = (std::numeric_limits<unsigned>::max)();

bool ReadUnsigned(const json& value, unsigned& output, std::string& error)
{
    std::uint64_t number = 0;
    if (!ReflectionDetail::ParseUInt64(value, number, 0.0, MaxTick, error))
        return false;
    output = static_cast<unsigned>(number);
    return true;
}
} // namespace

void ParticleEffectComponent::CaptureTrigger()
{
    if (!triggered_ && Owner())
    {
        triggerWorld_ = Owner()->WorldMatrix();
        triggered_ = true;
    }
}

void ParticleEffectComponent::Restart()
{
    tick_ = 0;
    remainder_ = 0;
    stop_ = -1;
    triggered_ = false;
    paused_ = false;
    CaptureTrigger();
}

void ParticleEffectComponent::Advance(float dt)
{
    if (paused_ || !std::isfinite(dt) || dt <= 0)
        return;
    CaptureTrigger();
    // The whole interval is evaluated analytically, including long real-time frames.
    const double total = remainder_ + double(dt) * timeScale_ * 60;
    const double whole = std::floor(total);
    remainder_ = total - whole;
    tick_ += static_cast<unsigned>((std::min)(whole, double(MaxTick - tick_)));
}

json ParticleEffectComponent::SerializeSource() const
{
    auto doc = Serialize(AgentDetailLevel::Full);
    doc.erase("solo");
    doc.erase("mute");
    if (triggered_) doc["trigger_world"] = triggerWorld_.m;
    if (stop_ >= 0) doc["stop_tick"] = static_cast<unsigned>(std::round(stop_ * 60));
    if (remainder_ > 0) doc["tick_fraction"] = remainder_;
    return doc;
}

bool ParticleEffectComponent::Deserialize(const json& data, std::string& error)
{
    if (!SceneComponent::Deserialize(data, error))
        return false;
    if (data.contains("tick") && !ReadUnsigned(data.at("tick"), tick_, error))
        return false;
    if (data.contains("stop_tick"))
    {
        unsigned stopTick = 0;
        if (!ReadUnsigned(data.at("stop_tick"), stopTick, error))
            return false;
        stop_ = stopTick / 60.0;
    }
    if (const auto it = data.find("tick_fraction"); it != data.end())
    {
        if (!it->is_number() || !(it->get<double>() >= 0 && it->get<double>() < 1))
        {
            error = "ParticleEffect.tick_fraction must be in [0,1).";
            return false;
        }
        remainder_ = it->get<double>();
    }
    if (const auto it = data.find("trigger_world"); it != data.end())
    {
        if (!it->is_array() || it->size() != 16 || std::any_of(it->begin(), it->end(),
            [](const json& v) { return !v.is_number() || !std::isfinite(v.get<float>()); }))
        {
            error = "ParticleEffect.trigger_world must contain 16 finite values.";
            return false;
        }
        for (unsigned i = 0; i != 16; ++i) triggerWorld_.m[i] = (*it)[i].get<float>();
        triggered_ = true;
    }
    return true;
}

std::unique_ptr<SceneComponent> ParticleEffectComponent::Clone() const
{
    auto copy = std::make_unique<ParticleEffectComponent>(*this);
    copy->triggered_ = false;
    copy->solo_.clear();
    copy->mute_.clear();
    return copy;
}

const TypeDesc& ParticleEffectComponent::StaticTypeDesc()
{
    using Effect = ParticleEffectComponent;
    static const TypeDesc desc = TypeBuilder<Effect>("ParticleEffect", "Named, layered GPU effect at 60 ticks/s.")
        .Field("enabled", &Effect::enabled_).Summary().Default(true)
        .Field("effect", &Effect::effect_).Summary()
            .OnChanged([](Effect& p) {
                p.solo_.clear();
                p.mute_.clear();
                p.triggered_ = false;
                p.tick_ = 0;
                p.remainder_ = 0;
                p.stop_ = -1;
            })
        .Field("seed", &Effect::seed_).Summary().Default(1u)
        .Field("paused", &Effect::paused_).Summary().Default(false)
        .Field("time_scale", &Effect::timeScale_).Range(0.01, 8).Default(1.0f)
        .Field("scale", &Effect::scale_).Range(0.001, 1000).Default(1.0f)
        .Field("tint", &Effect::tint_).AsColor().Range(0, 16)
        .Field("tick", &Effect::tick_).ReadOnly().Summary()
        .Field("solo", &Effect::solo_).ReadOnly().Summary()
        .Field("mute", &Effect::mute_).ReadOnly().Summary()
        .Action("seek", "Evaluate at an absolute tick. Pauses playback unless paused=false.",
            R"({"type":"object","required":["tick"],"properties":{"tick":{"type":"integer","minimum":0},"paused":{"type":"boolean"}}})"_schema,
            AgentPermission::RuntimeMutate,
            [](Effect& p, const json& args, bool& ok, std::string& error) -> json {
                unsigned tick = 0;
                ok = false;
                if (!args.contains("tick") || (args.contains("paused") && !args.at("paused").is_boolean()))
                {
                    error = "seek requires an integer tick and optional boolean paused.";
                    return {};
                }
                if (!ReadUnsigned(args.at("tick"), tick, error)) return {};
                p.CaptureTrigger();
                p.tick_ = tick;
                // Preserve the sub-tick accumulator so a preview can restore playback.
                p.paused_ = args.value("paused", true);
                p.MarkSceneDirty("effect.seek");
                ok = true;
                return p.Serialize(AgentDetailLevel::Summary);
            })
        .Action("restart", "Start a new emission at the current transform.",
            R"({"type":"object","properties":{"seed":{"type":"integer"}}})"_schema,
            AgentPermission::RuntimeMutate,
            [](Effect& p, const json& args, bool& ok, std::string& error) -> json {
                ok = false;
                if (args.contains("seed") && !ReadUnsigned(args.at("seed"), p.seed_, error)) return {};
                p.Restart();
                p.MarkSceneDirty("effect.restart");
                ok = true;
                return p.Serialize(AgentDetailLevel::Summary);
            })
        .Action("stop", "Stop emitting and let existing particles fade out.",
            R"({"type":"object"})"_schema, AgentPermission::RuntimeMutate,
            [](Effect& p, const json&, bool& ok, std::string&) -> json {
                if (p.stop_ < 0) p.stop_ = p.tick_ / 60.0;
                p.MarkSceneDirty("effect.stop");
                ok = true;
                return p.Serialize(AgentDetailLevel::Summary);
            })
        .Action("isolate", "Temporarily solo or mute a named layer. Empty arguments restore all layers.",
            R"({"type":"object","properties":{"solo":{"type":"string"},"mute":{"type":"string"}}})"_schema,
            AgentPermission::RuntimeMutate,
            [](Effect& p, const json& args, bool& ok, std::string& error) -> json {
                ok = false;
                const auto solo = args.value("solo", std::string{});
                const auto mute = args.value("mute", std::string{});
                if (!solo.empty() && !mute.empty())
                {
                    error = "Choose either solo or mute.";
                    return {};
                }
                if (!p.OwnerScene() || !p.OwnerScene()->ProceduralAssets().CheckEffect(p.effect_, solo, mute, error))
                    return {};
                p.solo_ = solo;
                p.mute_ = mute;
                p.MarkSceneDirty("effect.isolate");
                ok = true;
                return p.Serialize(AgentDetailLevel::Summary);
            })
        .Build();
    return desc;
}
} // namespace Aurora
