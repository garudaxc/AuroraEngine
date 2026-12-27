#include "Audio/AudioMixerInternal.h"
namespace Aurora::Audio
{
namespace
{
Json Vector(const Vector3f& v) { return Json::array({v.x, v.y, v.z}); }
Vector3f Vector(const Json& j)
{
    Vector3f v{j.at(0), j.at(1), j.at(2)};
    Require(Valid(v), "invalid saved spatial vector");
    return v;
}
Json Space(const Spatial& s)
{
    return {{"position", Vector(s.position)},
            {"velocity", Vector(s.velocity)},
            {"forward", Vector(s.forward)},
            {"node", s.node}};
}
void ReadSpace(const Json& j, Spatial& s)
{
    s.position = Vector(j.at("position"));
    s.velocity = Vector(j.at("velocity"));
    s.forward = Vector(j.at("forward"));
    s.node = Count(j.at("node"), "node");
}

Json Describe(const Voice& v, bool full)
{
    auto& c = *v.clip;
    Json view = {{"handle", v.handle},     {"tag", v.tag},        {"cue", v.cue->name},
                 {"clip", c.key},          {"bus", v.cue->bus},   {"source_frame", v.Frame()},
                 {"paused", v.paused},     {"loop", v.loop},      {"streaming", bool(v.stream)},
                 {"level", v.level},       {"fade", v.fade},      {"pan", v.pan},
                 {"occluded", v.occluded}, {"doppler", v.doppler}};
    if (v.stream)
        view["buffer"] = v.stream->Status();
    if (full)
    {
        view["emitter"] = Space(v.emitter);
        view["pitch"] = v.pitch;
        view["gain"] = v.gain;
        view["blocker"] = v.blocker;
        view["checked_frame"] = v.checked ? v.checked - 1 : 0;
        view["attenuation"] = v.attenuation;
        view["frames"] = c.format.frames;
        view["source_rate"] = c.format.rate;
        view["cursor"] = v.cursor;
        view["loop_count"] = !v.loop || v.cursor < c.end ? 0 : 1 + (uint64_t(v.cursor) - c.end) / (c.end - c.begin);
    }
    return view;
}
} // namespace

Json Mixer::Voices(bool onlyStreams, bool full) const
{
    auto list = Json::array();
    size_t omitted = 0;
    for (auto& [id, v] : impl_->voices)
    {
        if (onlyStreams && !v.stream)
            continue;
        if (!full && list.size() >= 16)
        {
            ++omitted;
            continue;
        }
        list.push_back(Describe(v, full));
    }
    return {{"voices", list}, {"omitted", omitted}, {"truncated", omitted > 0}, {"epoch", impl_->epoch}};
}

Json Mixer::Assets(const std::string& filter, bool full) const
{
    auto list = Json::array();
    size_t omitted = 0;
    auto match = [&](const std::string& id)
    {
        if (id.find(filter) == std::string::npos)
            return false;
        if (list.size() >= (full ? 1024 : 32))
        {
            ++omitted;
            return false;
        }
        return true;
    };
    for (auto& [id, c] : impl_->library->clips)
        if (match(id))
        {
            const auto& f = c->format;
            list.push_back({{"id", id},
                            {"kind", f.codec == "generator" ? "recipe" : "clip"},
                            {"codec", f.codec},
                            {"frames", f.frames},
                            {"channels", f.channels},
                            {"rate", f.rate},
                            {"loop_frames", {c->begin, c->end}},
                            {"load", c->Stream() ? "stream" : "resident"},
                            {"version", c->version}});
        }
    for (auto& [id, c] : impl_->library->cues)
        if (match(id))
        {
            Json item = {{"id", id}, {"kind", "cue"}, {"bus", c->bus}, {"spatial", c->spatial}, {"loop", c->loop}};
            if (full)
                for (auto& o : c->choices)
                    item["variants"].push_back({{"source", o.clip->key}, {"surface", o.surface}, {"weight", o.weight}});
            list.push_back(item);
        }
    return {{"assets", list}, {"omitted", omitted}, {"truncated", omitted > 0}};
}

Json Mixer::Status() const
{
    auto& m = *impl_;
    auto out = m.output.Status();
    auto streams =
        std::count_if(m.voices.begin(), m.voices.end(), [](const auto& p) { return p.second.stream != nullptr; });
    out.update({{"sample_rate", SampleRate},
                {"frame", m.frame},
                {"epoch", m.epoch},
                {"output_paused", m.silenced},
                {"clips", m.library->clips.size()},
                {"cues", m.library->cues.size()},
                {"resident_bytes", m.library->residentBytes},
                {"voices", m.voices.size()},
                {"streams", streams},
                {"completed", m.completed},
                {"stolen", m.stolen},
                {"missing_frames", m.missing},
                {"failed", m.failed},
                {"last_error", m.lastError},
                {"limited_samples", m.clipped},
                {"occlusion_enabled", bool(occlusion)},
                {"raycasts", m.checks}});
    for (auto& [name, g] : m.gains)
        out["buses"][name] = {{"gain", g.target}, {"mute", g.mute}, {"peak", g.peak}};
    return out;
}

Json Mixer::Capture() const
{
    auto& m = *impl_;
    Json state = {{"version", 1},
                  {"catalog", m.library->version},
                  {"frame", m.frame},
                  {"next", m.next},
                  {"cooldown", m.cooldown},
                  {"listener", Space(m.listener)},
                  {"right", Vector(m.listener.right)},
                  {"voices", Json::array()}};
    for (auto& [name, g] : m.gains)
        state["buses"][name] = {g.level, g.target, g.peak, g.mute};
    for (auto& [id, v] : m.voices)
    {
        // Device lead, I/O state and runtime generation are intentionally excluded.
        state["voices"].push_back({{"id", uint32_t(id)},
                                   {"cue", v.cue->name},
                                   {"tag", v.tag},
                                   {"clip", v.clip->key},
                                   {"version", v.clip->version},
                                   {"emitter", Space(v.emitter)},
                                   {"cursor", v.cursor},
                                   {"paused", v.paused},
                                   {"loop", v.loop},
                                   {"ending", v.ending},
                                   {"blocker", v.blocker},
                                   {"checked", v.checked},
                                   {"delay", v.delay},
                                   {"fade_total", v.fadeTotal},
                                   {"fade_elapsed", v.fadeElapsed},
                                   {"pitch", v.pitch},
                                   {"variation", v.variation},
                                   {"gain", v.gain},
                                   {"attenuation", v.attenuation},
                                   {"pan", v.pan},
                                   {"doppler", v.doppler},
                                   {"occluded", v.occluded},
                                   {"fade", v.fade},
                                   {"fade_from", v.fadeFrom},
                                   {"fade_to", v.fadeTo},
                                   {"lowpass", v.lowPass},
                                   {"level", v.level},
                                   {"recovery", v.recovery}});
    }
    return state;
}

bool Mixer::Restore(const Json& state, std::string& error)
try
{
    auto& m = *impl_;
    Require(state.at("version") == 1 && state.at("catalog").get<uint64_t>() == m.library->version &&
                state.at("voices").size() <= MaxVoices,
            "incompatible audio catalog or checkpoint");
    auto gains = m.gains;
    for (auto& [name, gain] : gains)
    {
        auto& g = state.at("buses").at(name);
        gain = {g.at(0), g.at(1), g.at(2), g.at(3)};
    }
    const auto epoch = m.epoch + 1;
    Listener listener;
    ReadSpace(state.at("listener"), listener);
    listener.right = Vector(state.at("right"));
    std::map<Handle, Voice> voices;
    size_t streams = 0;
    for (const auto& j : state.at("voices"))
    {
        Voice v;
        v.handle = (uint64_t(epoch) << 32) | j.at("id").get<uint32_t>();
        v.cue = m.library->cues.at(j.at("cue").get<std::string>());
        v.clip = m.library->clips.at(j.at("clip").get<std::string>());
        Require(v.clip->version == Count(j.at("version"), "version"), "audio source version changed");
        v.tag = j.at("tag").get<std::string>();
        ReadSpace(j.at("emitter"), v.emitter);
        v.cursor = j.at("cursor");
        v.paused = j.at("paused");
        v.loop = j.at("loop");
        v.ending = j.at("ending");
        v.blocker = j.at("blocker");
        v.checked = j.at("checked");
        v.delay = j.at("delay");
        v.fadeTotal = j.at("fade_total");
        v.fadeElapsed = j.at("fade_elapsed");
        v.pitch = j.at("pitch");
        v.variation = j.at("variation");
        v.gain = j.at("gain");
        v.attenuation = j.at("attenuation");
        v.pan = j.at("pan");
        v.doppler = j.at("doppler");
        v.occluded = j.at("occluded");
        v.fade = j.at("fade");
        v.fadeFrom = j.at("fade_from");
        v.fadeTo = j.at("fade_to");
        v.lowPass = j.at("lowpass");
        v.level = j.at("level");
        v.recovery = j.at("recovery");
        Require(v.cursor >= 0 && v.cursor < double(1ull << 53) && (v.loop || v.cursor < v.clip->format.frames) &&
                    v.fadeElapsed <= v.fadeTotal && v.pitch > 0 && v.gain >= 0,
                "bad saved audio transport");
        if (v.clip->Stream())
        {
            Require(++streams <= MaxStreams, "stream capacity exceeded");
            v.stream = std::make_unique<Stream>(v.clip, v.loop, uint64_t(v.cursor));
            Stereo sample;
            if (v.stream->Copy(uint64_t(v.cursor), 1, &sample, true, error) != 1)
                return false;
        }
        Require(voices.emplace(v.handle, std::move(v)).second, "duplicate saved voice");
    }
    auto cooldown = state.at("cooldown").get<std::map<std::string, uint64_t>>();
    auto frame = Count(state.at("frame"), "frame");
    auto next = state.at("next").get<uint32_t>();
    m.output.Flush();
    m.frame = frame;
    m.next = next;
    m.epoch = epoch;
    m.gains = std::move(gains);
    m.cooldown = std::move(cooldown);
    m.voices = std::move(voices);
    m.listener = listener;
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

CheckpointProvider Mixer::Checkpoint()
{
    return {[this] { return Capture(); }, [this](const Json& j, std::string& err) { return Restore(j, err); },
            CheckpointProvider::Phase::Dependent};
}
} // namespace Aurora::Audio
