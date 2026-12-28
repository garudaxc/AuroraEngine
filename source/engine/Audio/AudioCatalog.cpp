#include "Audio/AudioDetail.h"
#include "Core/AgentTypes.h"
#include <fstream>
#include <set>

namespace Aurora::Audio
{
namespace
{
constexpr float Tau = 6.283185307179586f;
constexpr uint64_t ResidentBudget = 64ull * 1024 * 1024;

fs::path Inside(const fs::path& root, const std::string& filename)
{
    auto rel = fs::u8path(filename);
    Require(!filename.empty() && !rel.has_root_path() && filename.find(':') == std::string::npos &&
                filename.find('\0') == std::string::npos,
            "expected a relative audio path");
    auto base = fs::canonical(root), file = fs::canonical(base / rel);
    auto resolved = file.lexically_relative(base);
    Require(!resolved.empty() && *resolved.begin() != ".." && fs::is_regular_file(file),
            "audio file is outside the mounted library");
    return file;
}

void CheckId(const std::string& id)
{
    Require(!id.empty() && id.size() <= 128 && id.find('\0') == std::string::npos, "bad audio identifier");
}

std::shared_ptr<Clip> ReadClip(const std::string& id, const Json& j, const fs::path& root, uint64_t used,
                               const PackageIndex* archive)
{
    auto clip = std::make_shared<Clip>();
    clip->key = id;
    const auto name = j.at("file").get<std::string>();
    if (archive)
    {
        Require(archive->count(name) != 0, "missing packaged clip: " + name);
        clip->file = archive->at(name);
    }
    else
    {
        auto path = Inside(root, name);
        clip->file = {path, path.extension().u8string(), 0, fs::file_size(path)};
    }
    auto policy = j.value("load", "auto");
    Require(policy == "auto" || policy == "stream" || policy == "resident", "unknown clip load policy");
    auto bytes = clip->file.bytes;
    auto& f = clip->format;
    std::unique_ptr<Decoder> decoder;
    if (j.contains("frames"))
    {
        // Published assets carry audited decoder metadata. Opening long files and
        // building an MP3 seek table are deferred to the stream worker.
        auto rate = Count(j.at("rate"), "rate"), channels = Count(j.at("channels"), "channels");
        f.frames = Count(j.at("frames"), "frames");
        f.codec = j.at("codec").get<std::string>();
        Require(f.frames && f.frames < (1ull << 48) && rate >= 8000 && rate <= 192000 && channels > 0 &&
                    channels <= 2 && (f.codec == "flac" || f.codec == "wav" || f.codec == "mp3") &&
                    Count(j.at("bytes"), "bytes") == bytes,
                id + ": invalid or stale stream metadata");
        f.rate = uint32_t(rate);
        f.channels = uint32_t(channels);
    }
    else
    {
        decoder = std::make_unique<Decoder>(clip->file);
        f = decoder->Info();
    }
    clip->version =
        HashSeed64(HashString64(j.dump()),
                   HashSeed64(bytes, uint64_t(fs::last_write_time(clip->file.path).time_since_epoch().count())));
    clip->end = f.frames;
    if (j.contains("loop_frames"))
    {
        const auto& range = j.at("loop_frames");
        Require(range.is_array() && range.size() == 2, "loop_frames must be [start,end]");
        clip->begin = Count(range.at(0), "loop start");
        clip->end = Count(range.at(1), "loop end");
        Require(clip->begin < clip->end && clip->end <= f.frames, "invalid loop points");
    }
    if (policy == "resident" || (policy == "auto" && f.frames * sizeof(Stereo) <= 512 * 1024))
    {
        Require(f.frames * sizeof(Stereo) <= ResidentBudget - used, "audio resident budget exceeded");
        if (!decoder)
            decoder = std::make_unique<Decoder>(clip->file);
        Require(f.frames == decoder->Info().frames && f.channels == decoder->Info().channels &&
                    f.rate == decoder->Info().rate,
                "resident file changed");
        clip->pcm.resize(size_t(f.frames));
        Require(decoder->Read(clip->pcm.data(), clip->pcm.size()) == clip->pcm.size(), "short resident read");
    }
    return clip;
}

void Insert(Catalog& cat, const std::shared_ptr<Clip>& clip)
{
    CheckId(clip->key);
    Require(cat.clips.emplace(clip->key, clip).second, "duplicate clip or recipe name");
    cat.residentBytes += clip->pcm.size() * sizeof(Stereo);
    Require(cat.residentBytes <= ResidentBudget, "audio resident budget exceeded");
    cat.version = HashSeed64(cat.version, clip->version);
}
} // namespace

// Compile and pre-render a finite, feed-forward mono graph. A loop is a clip
// with a sample cursor, so no per-voice DSP graph or pointer enters a save.
std::vector<Stereo> Synthesize(const Json& recipe)
{
    auto& nodes = recipe.at("nodes");
    Require(nodes.is_object() && !nodes.empty() && nodes.size() <= 48, "expected 1..48 AudioGen nodes");
    auto count = size_t(Value(recipe, "seconds", .25f, .001f, 5) * SampleRate + .5f);
    Require(count * nodes.size() <= 4 * 1024 * 1024, "AudioGen work budget exceeded");
    const auto seed = Count(recipe.value("seed", Json(1)), "seed");
    std::set<std::string> stack;
    std::map<std::string, std::vector<float>> data;
    auto eval = [&](auto& self, const std::string& key) -> const std::vector<float>&
    {
        Require(!stack.count(key), "AudioGen cycle at " + key);
        if (data.count(key))
            return data.at(key);
        stack.insert(key);
        const auto& node = nodes.at(key);
        const auto op = node.at("op").get<std::string>();
        auto& out = data[key];
        out.resize(count);
        if (op == "sine")
        {
            auto rate = Value(node, "hz", 500, 1, 20000);
            auto phase = Value(node, "phase", 0, -Tau, Tau);
            auto slide = Value(node, "end_hz", rate, 1, 20000);
            for (size_t k = 0; k < count; ++k)
            {
                out[k] = std::sin(phase);
                phase += Tau * (rate + (slide - rate) * float(k) / float(count)) / SampleRate;
                if (phase > Tau)
                    phase -= Tau;
            }
        }
        else if (op == "noise")
        {
            uint64_t s = HashSeed64(seed, HashString64(key));
            for (auto& sample : out)
            {
                s = SplitMix64(s);
                sample = float(s >> 40) * (2.f / 16777216.f) - 1;
            }
        }
        else if (op == "mix")
        {
            auto& inputs = node.at("inputs");
            Require(inputs.is_array() && !inputs.empty() && inputs.size() <= 16, "bad mixer arity");
            for (auto& id : inputs)
            {
                auto& input = self(self, id.template get<std::string>());
                for (size_t k = 0; k < count; ++k)
                    out[k] += input[k];
            }
        }
        else
        {
            auto& input = self(self, node.at("input").template get<std::string>());
            if (op == "envelope")
            {
                auto attack = Value(node, "attack_s", .002f, 0, 5) * SampleRate;
                auto decay = Value(node, "decay_s", .1f, .0001f, 5) * SampleRate;
                for (size_t k = 0; k < count; ++k)
                {
                    auto t = float(k);
                    out[k] = input[k] * (t < attack ? t / attack : std::exp(-(t - attack) / decay)) *
                             std::min(1.f, float(count - 1 - k) / 64.f);
                }
            }
            else if (op == "lowpass")
            {
                float alpha = 1 - std::exp(-Tau * Value(node, "hz", 1000, 10, 22000) / SampleRate), history = 0;
                for (size_t k = 0; k < count; ++k)
                    out[k] = (history += alpha * (input[k] - history));
            }
            else if (op == "delay")
            {
                auto lag = size_t(Value(node, "delay_s", .02f, 0, 2) * SampleRate);
                for (size_t k = lag; k < count; ++k)
                    out[k] = input[k - lag];
            }
            else if (op == "pitch")
            {
                auto speed = Value(node, "ratio", 1, .125f, 4);
                for (size_t k = 0; k < count; ++k)
                {
                    auto f = float(k) * speed;
                    auto index = size_t(f);
                    if (index + 1 >= count)
                        break;
                    out[k] = input[index] + (input[index + 1] - input[index]) * (f - float(index));
                }
            }
            else
                Require(op == "gain", "unsupported AudioGen op: " + op);
            if (op == "gain")
                out = input;
        }
        const float gain = Value(node, "gain", 1, -8, 8);
        for (auto& v : out)
        {
            v *= gain;
            Require(std::abs(v) <= 128, "AudioGen overflow");
        }
        stack.erase(key);
        return out;
    };
    auto& samples = eval(eval, recipe.at("output").get<std::string>());
    Require(data.size() == nodes.size(), "unused AudioGen nodes");
    std::vector<Stereo> pcm;
    pcm.reserve(count);
    for (auto value : samples)
        pcm.push_back({value, value});
    return pcm;
}

bool ValidateRecipe(const Json& recipe, std::string& error)
try
{
    Synthesize(recipe);
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

Catalog Compile(const Json& document, const fs::path& root, const PackageIndex* archive)
{
    Require(document.at("schema_version") == 1, "unsupported audio catalog");
    Catalog result;
    result.version = HashString64(document.dump());
    auto clips = document.value("clips", Json::object());
    auto recipes = document.value("recipes", Json::object());
    auto cues = document.value("cues", Json::object());
    Require(clips.is_object() && recipes.is_object() && cues.is_object() && clips.size() + recipes.size() <= 4096 &&
                cues.size() <= 4096,
            "invalid audio catalog or capacity");
    for (auto& [id, j] : clips.items())
        Insert(result, ReadClip(id, j, root, result.residentBytes, archive));
    for (auto& [id, j] : recipes.items())
    {
        auto clip = std::make_shared<Clip>();
        clip->key = id;
        clip->version = HashString64(j.dump());
        clip->pcm = Synthesize(j);
        clip->end = clip->format.frames = clip->pcm.size();
        Insert(result, clip);
    }
    for (auto& [id, j] : cues.items())
    {
        CheckId(id);
        auto c = std::make_shared<Cue>();
        c->name = id;
        c->bus = j.value("bus", "SFX");
        Require(std::find(Buses.begin() + 1, Buses.end(), c->bus) != Buses.end(), id + ": unknown bus");
        c->gain = Value(j, "gain", 1, 0, 4);
        c->pitch = Value(j, "pitch", 1, .125f, 4);
        c->variation = Value(j, "variation", 0, 0, .49f);
        c->priority = int(Value(j, "priority", 50, 0, 255));
        c->cooldown = uint64_t(Value(j, "cooldown_s", 0, 0, 3600) * SampleRate);
        c->loop = j.value("loop", false);
        c->spatial = j.value("spatial", false);
        c->doppler = j.value("doppler", c->spatial);
        c->occlude = j.value("occlusion", c->spatial);
        c->nearM = Value(j, "min_m", 1, 0, 100000);
        c->farM = Value(j, "max_m", 30, 0, 100000);
        c->inner = Value(j, "inner_deg", 180, 0, 180);
        c->outer = Value(j, "outer_deg", 180, 0, 180);
        c->outerGain = Value(j, "outer_gain", .25f, 0, 1);
        Require(c->nearM < c->farM && c->inner <= c->outer, "invalid range or cone: " + id);
        auto variants = j.contains("variants") ? j.at("variants") : Json::array({j});
        Require(variants.is_array() && !variants.empty() && variants.size() <= 32, "invalid audio variants");
        bool fallback = false;
        for (auto& v : variants)
        {
            Require(v.contains("clip") != v.contains("recipe"), "cue requires one clip or recipe");
            auto key = v.at(v.contains("clip") ? "clip" : "recipe").get<std::string>();
            Require(result.clips.count(key) != 0 && recipes.contains(key) == v.contains("recipe"),
                    "missing audio source " + key);
            auto clip = result.clips.at(key);
            Require(!c->spatial || clip->format.channels == 1 || j.value("downmix", false),
                    "3D stereo needs downmix:true");
            auto surface = v.value("surface", "default");
            fallback |= surface == "default";
            c->choices.push_back({clip, surface, Value(v, "weight", 1, .00001f, 1000)});
        }
        Require(fallback, "cue needs a default variant");
        result.cues[id] = c;
    }
    return result;
}

Json Schema()
{
    static const auto schema = R"({
        "schema_version":1,
        "formats":["wav","flac","mp3"],
        "policies":["auto","stream","resident"],
        "operators":["sine","noise","lowpass","gain","delay","envelope","mix","pitch"],
        "loop":"[start,end) in source PCM frames"
    })"_schema;
    auto result = schema.Get();
    result["rate"] = SampleRate;
    result["buses"] = Buses;
    result["max_voices"] = MaxVoices;
    result["max_streams"] = MaxStreams;
    return result;
}
} // namespace Aurora::Audio
