#include "Audio/AudioAgent.h"
#include "Audio/AudioDetail.h"

namespace Aurora::Audio
{
namespace
{
Vector3f Vec(const Json& j)
{
    Require(j.is_array() && j.size() == 3, "expected a 3D vector");
    Vector3f value{j.at(0), j.at(1), j.at(2)};
    Require(Valid(value), "non-finite 3D vector");
    return value;
}
Request Parse(const Json& p)
{
    Request q;
    q.cue = p.at("cue").get<std::string>();
    q.gain = Value(p, "gain", 1, 0, 4);
    q.pitch = Value(p, "pitch", 1, .125f, 4);
    q.seed = Count(p.value("seed", Json(1)), "seed");
    q.tag = p.value("tag", "");
    q.surface = p.value("surface_id", "");
    if (p.contains("loop"))
        q.loop = p.at("loop").get<bool>() ? 1 : 0;
    if (p.contains("position"))
        q.emitter.position = Vec(p.at("position"));
    if (p.contains("velocity"))
        q.emitter.velocity = Vec(p.at("velocity"));
    if (p.contains("forward"))
        q.emitter.forward = Vec(p.at("forward"));
    if (p.contains("delay_frames"))
    {
        auto frames = Count(p.at("delay_frames"), "delay_frames");
        Require(frames <= SampleRate * 60, "delay too long");
        q.delayFrames = uint32_t(frames);
    }
    return q;
}
Handle Id(const Json& p) { return Count(p.at("handle"), "handle"); }
uint32_t Fade(const Json& p, float fallback)
{
    return uint32_t(Value(p, "fade_s", fallback, 0, 60) * SampleRate + .5f);
}
} // namespace

Commands::Commands(AgentServer& server, Mixer& mixer) : AgentCommandScope(server)
{
    constexpr auto read = Permission::ReadOnly, write = Permission::RuntimeMutate;
    Add("audio.schema", "Supported audio formats and synthesis operators", Json::object(), read,
        [](const Json&, bool) { return Schema(); });
    Add("audio.status", "Mixer clock, buses, buffers and device state", Json::object(), read,
        [&mixer](const Json&, bool) { return mixer.Status(); });
    Add("audio.validate", "Validate a bounded procedural recipe", {{"recipe", "object"}}, read,
        [](const Json& p, bool)
        {
            std::string error;
            auto valid = ValidateRecipe(p.at("recipe"), error);
            return Json{{"valid", valid}, {"error", error}};
        });
    Add("audio.search", "Search mounted audio IDs", {{"query", "string?"}}, read,
        [&mixer](const Json& p, bool full) { return mixer.Assets(p.value("query", ""), full); });
    Add("audio.inspect", "Inspect a source or cue", {{"id", "string"}}, read,
        [&mixer](const Json& p, bool)
        {
            auto id = p.at("id").get<std::string>();
            auto matches = mixer.Assets(id, true);
            auto result = Json::array();
            for (auto& o : matches.at("assets"))
                if (o.at("id") == id)
                    result.push_back(o);
            Require(!result.empty(), "unknown audio asset");
            return Json{{"assets", result}};
        });
    for (bool stream : {false, true})
        Add(stream ? "audio.streams" : "audio.voices", "List live source cursors and buffering", Json::object(), read,
            [&mixer, stream](const Json&, bool full) { return mixer.Voices(stream, full); });
    const Json request = {{"cue", "string"},         {"loop", "bool?"},          {"tag", "string?"},
                          {"position", "vec3?"},     {"velocity", "vec3?"},      {"forward", "vec3?"},
                          {"gain", "[0,4]"},         {"pitch", "[0.125,4]"},     {"seed", "uint64?"},
                          {"surface_id", "string?"}, {"delay_frames", "uint32?"}};
    auto render = [&mixer](const Json& p, bool save)
    {
        auto frames = uint32_t(Value(p, "seconds", 1, .001f, save ? 60.f : 5.f) * SampleRate + .5f);
        std::string error;
        std::vector<Stereo> samples;
        if (!mixer.Render(Parse(p), frames, samples, error))
            throw std::invalid_argument(error);
        float peak = 0;
        double sum = 0;
        for (auto s : samples)
        {
            peak = std::max({peak, std::abs(s.left), std::abs(s.right)});
            sum += s.left * s.left + s.right * s.right;
        }
        Json result = {
            {"frames", frames}, {"rate", SampleRate}, {"peak", peak}, {"rms", std::sqrt(sum / (2 * frames))}};
        if (save)
        {
            auto path = fs::u8path(p.at("path").get<std::string>());
            if (!WriteWav(path, samples.data(), samples.size(), error))
                throw std::invalid_argument(error);
            result["path"] = path.u8string();
        }
        return result;
    };
    auto preview = request;
    preview["seconds"] = "0.001..5";
    Add("audio.preview", "Render a cue to an isolated meter", preview, read,
        [render](const Json& p, bool) { return render(p, false); });
    preview["path"] = "output.wav";
    preview["seconds"] = "0.001..60";
    Add("audio.export", "Write an isolated stereo WAV", preview, Permission::AssetPersist,
        [render](const Json& p, bool) { return render(p, true); });
    Add("audio.play", "Play a mounted cue", request, write,
        [&mixer](const Json& p, bool)
        {
            std::string error;
            auto id = mixer.Play(Parse(p), error);
            Require(id != 0, error);
            return Json{{"handle", id}};
        });
    Add("audio.audition", "Audition a short cue independently of simulation time", request, write,
        [&mixer](const Json& p, bool)
        {
            std::string error;
            if (!mixer.Audition(Parse(p), error))
                throw std::invalid_argument(error);
            return Json{{"submitted", true}};
        });
    Add("audio.reload", "Validate and swap the mounted catalog", Json::object(), write,
        [&mixer](const Json&, bool)
        {
            std::string error;
            if (!mixer.Reload(error))
                throw std::invalid_argument(error);
            return mixer.Status();
        });
    Add("audio.set_bus", "Set internal gain and mute", {{"bus", "string"}, {"gain", "[0,4]"}, {"mute", "bool?"}}, write,
        [&mixer](const Json& p, bool)
        {
            Require(mixer.SetBus(p.at("bus").get<std::string>(), Value(p, "gain", 1, 0, 4), p.value("mute", false)),
                    "unknown bus");
            return mixer.Status().at("buses");
        });
    for (auto op : {"pause", "resume", "stop", "seek", "crossfade"})
    {
        std::string operation = op;
        Json spec = {{"handle", "uint64"}};
        if (operation == "seek")
            spec["frame"] = "source PCM frame";
        if (operation == "crossfade")
            spec.update(request);
        if (operation == "stop" || operation == "crossfade")
            spec["fade_s"] = "0..60";
        Add("audio." + operation, "Control an active voice", spec, write,
            [&mixer, operation](const Json& p, bool)
            {
                auto handle = Id(p);
                std::string error;
                if (operation == "seek")
                {
                    if (!mixer.Seek(handle, Count(p.at("frame"), "frame"), error))
                        throw std::invalid_argument(error);
                }
                else if (operation == "crossfade")
                {
                    handle = mixer.Crossfade(handle, Parse(p), Fade(p, .25f), error);
                    Require(handle != 0, error);
                }
                else if (operation == "stop")
                    Require(mixer.Stop(handle, Fade(p, 0)), "unknown voice");
                else
                    Require(mixer.Pause(handle, operation == "pause"), "unknown voice");
                return Json{{"handle", handle}};
            });
    }
}
} // namespace Aurora::Audio
