#include "Scene/ParticleEffect.h"
#include "Core/DeterministicRandom.h"
#include "Render/MeshGen/ProceduralMaterial.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <string_view>

namespace Aurora
{
namespace
{
using nlohmann::json;
constexpr unsigned MaxCandidates = 65536;
constexpr unsigned MaxCycles = 64;
constexpr unsigned MaxLayers = 64;
constexpr unsigned MaxKeys = 8;
// Time comparisons use a sub-tick tolerance to keep decimal boundary births stable.
constexpr double Epsilon = 1e-9;

[[noreturn]] void Invalid(const std::string& path, const std::string& reason)
{
    throw std::invalid_argument(path + ": " + reason);
}

double Number(const json& value, const std::string& path, double lo, double hi)
{
    if (!value.is_number() || !std::isfinite(value.get<double>()) ||
        value.get<double>() < lo || value.get<double>() > hi)
        Invalid(path, "expected a finite number in [" + std::to_string(lo) + ", " + std::to_string(hi) + "]");
    return value.get<double>();
}

// Keep diagnostics on the same field path for both Agent requests and scene loads.
struct Fields
{
    const json& data;
    std::string path;

    Fields(const json& source, std::string name, std::initializer_list<std::string_view> keys)
        : data(source), path(std::move(name))
    {
        if (!data.is_object())
            Invalid(path, "expected an object");
        for (auto it = data.begin(); it != data.end(); ++it)
            if (std::find(keys.begin(), keys.end(), std::string_view(it.key())) == keys.end())
                Invalid(path + "." + it.key(), "unknown field, see vfx.schema");
    }

    const json& Child(const char* key) const
    {
        static const json empty = json::object();
        const auto it = data.find(key);
        return it != data.end() ? *it : empty;
    }

    std::string Text(const char* key, std::string fallback = {}) const
    {
        if (!data.contains(key))
            return fallback;
        const auto& value = data.at(key);
        if (!value.is_string() || value.get_ref<const std::string&>().empty() ||
            value.get_ref<const std::string&>().find('\0') != std::string::npos)
            Invalid(path + "." + key, "expected a non-empty string");
        return value.get<std::string>();
    }

    template<class T>
    T Read(const char* key, T fallback, double lo, double hi) const
    {
        if (!data.contains(key))
            return fallback;
        const auto& v = data.at(key);
        if (std::numeric_limits<T>::is_integer && !v.is_number_integer())
            Invalid(path + "." + key, "expected an integer");
        return static_cast<T>(Number(v, path + "." + key, lo, hi));
    }

    template<class T>
    void Range(const char* key, T& low, T& high, double lo, double hi) const
    {
        if (!data.contains(key))
            return;
        const auto& v = data.at(key);
        const auto field = path + "." + key;
        if (!v.is_array())
            low = high = static_cast<T>(Number(v, field, lo, hi));
        else
        {
            if (v.size() != 2)
                Invalid(field, "expected a number or [min, max]");
            low = static_cast<T>(Number(v[0], field + "[0]", lo, hi));
            high = static_cast<T>(Number(v[1], field + "[1]", lo, hi));
            if (high < low)
                Invalid(field, "max must be >= min");
        }
    }

    void Vector(const char* key, Vector3f& out, double lo = -10000, bool unit = false) const
    {
        if (!data.contains(key))
            return;
        const auto& v = data.at(key);
        const auto field = path + "." + key;
        if (!v.is_array() || v.size() != 3)
            Invalid(field, "expected [x, y, z]");
        for (size_t i = 0; i < 3; ++i)
            out[i] = static_cast<float>(Number(v[i], field, lo, 10000));
        if (unit)
        {
            if (out.LengthSQ() < 1e-12f)
                Invalid(field, "direction must be nonzero");
            out.Normalize();
        }
    }

    Vector4f Color(const char* key, Vector4f fallback) const
    {
        if (!data.contains(key))
            return fallback;
        const auto& v = data.at(key);
        const auto field = path + "." + key;
        Vector4f out(1, 1, 1, 1);
        if (v.is_array() && (v.size() == 3 || v.size() == 4))
        {
            for (size_t i = 0; i < v.size(); ++i)
                out[i] = static_cast<float>(Number(v[i], field, 0, 1));
            return out;
        }
        const auto hex = Text(key);
        if ((hex.size() != 7 && hex.size() != 9) || hex[0] != '#' ||
            hex.find_first_not_of("0123456789ABCDEFabcdef", 1) != std::string::npos)
            Invalid(field, "expected #RRGGBB, #RRGGBBAA, or linear RGB(A) in [0,1]");
        for (size_t i = 0; i < hex.size() / 2; ++i)
        {
            const auto c = static_cast<float>(std::stoul(hex.substr(1 + i * 2, 2), nullptr, 16)) / 255.f;
            out[i] = i == 3 ? c : (c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f));
        }
        return out;
    }

    EffectLayer::Curve Curve(const char* key, float fallback, double maxValue) const
    {
        if (!data.contains(key) || data.at(key).is_number())
            return {{0.f, Read(key, fallback, 0, maxValue)}};
        const auto& values = data.at(key);
        const auto field = path + "." + key;
        if (!values.is_array() || values.empty() || values.size() > MaxKeys)
            Invalid(field, "expected a scalar or 1..8 [age, value] keys");
        EffectLayer::Curve result;
        for (const auto& pair : values)
        {
            const auto index = field + "[" + std::to_string(result.size()) + "]";
            if (!pair.is_array() || pair.size() != 2)
                Invalid(index, "expected [normalized age, value]");
            const auto age = static_cast<float>(Number(pair[0], index + "[0]", 0, 1));
            if (!result.empty() && age <= result.back().first)
                Invalid(index, "key ages must strictly increase");
            result.emplace_back(age, static_cast<float>(Number(pair[1], index + "[1]", 0, maxValue)));
        }
        return result;
    }
};

void CheckMask(const Fields& mask, unsigned columns, unsigned rows)
{
    const auto& m = mask.data;
    if (m.empty())
        return;
    if (m.contains("graph") + m.contains("recipe") + m.contains("file") != 1)
        Invalid(mask.path, "specify exactly one of graph, recipe or file");
    const auto channel = mask.Text("channel", "r");
    if (channel != "r" && channel != "g" && channel != "b" && channel != "a" && channel != "rgba")
        Invalid(mask.path + ".channel", "expected r, g, b, a or rgba");
    if (m.contains("file"))
    {
        const auto file = mask.Text("file");
        if (file[0] == '/' || file.find_first_of(":\\*?\"<>|") != std::string::npos ||
            std::any_of(file.begin(), file.end(), [](unsigned char c) { return c < 32; }) ||
            file.find("..") != std::string::npos || file.find("//") != std::string::npos ||
            file.find("/./") != std::string::npos || file.rfind("./", 0) == 0 ||
            file.size() < 5 || file.substr(file.size() - 4) != ".png")
            Invalid(mask.path + ".file", "use a package-relative PNG path with forward slashes and no parent segments");
        if (m.contains("seed") || m.contains("resolution") || m.contains("node"))
            Invalid(mask.path, "seed, resolution and node apply only to generated masks");
        return;
    }
    mask.Read("seed", 0u, 0, UINT32_MAX);
    const auto size = mask.Read("resolution", 128u, 1, 1024);
    if (size % columns || size % rows)
        Invalid(mask.path + ".resolution", "generated mask size must be divisible by atlas columns and rows");
    const auto node = mask.Text("node");
    if (m.contains("recipe"))
    {
        const auto recipe = mask.Text("recipe");
        if (recipe != "energy" && recipe != "clouds" && recipe != "fire" && recipe != "lightning")
            Invalid(mask.path + ".recipe", "expected energy, clouds, fire or lightning");
        return; // Packaged files are resolved on the render host.
    }
    const auto& source = m.at("graph");
    if (!source.contains("nodes") || !source.at("nodes").is_object() || source.at("nodes").empty() ||
        source.at("nodes").size() > 64)
        Invalid(mask.path + ".graph.nodes", "expected 1..64 TextureGraph nodes");
    json request{{"graph", source}};
    if (!node.empty())
        request["graph"]["output"] = node;
    size_t dispatches = 0;
    std::string error;
    std::vector<std::string> inputs;
    if (!MeshGen::ValidateTextureGraphRequest(request, false, dispatches, error, &inputs))
        Invalid(mask.path + ".graph", error);
    if (!inputs.empty())
        Invalid(mask.path + ".graph", "unbound inputs " + json(inputs).dump());
    if (dispatches * size * size > 64u * 1024u * 1024u)
        Invalid(mask.path + ".resolution", "reduce mask size or graph complexity");
}

EffectLayer ReadLayer(const json& input, size_t index, double period)
{
    const Fields layer(input, "definition.layers[" + std::to_string(index) + "]",
        {"id", "start", "space", "emit", "motion", "render", "curves"});
    EffectLayer l;
    l.id = layer.Text("id");
    if (l.id.empty() || l.id.size() > 128)
        Invalid(layer.path + ".id", "expected a stable, non-empty layer id (up to 128 bytes)");
    l.salt = static_cast<unsigned>(HashString64(l.id));
    l.start = layer.Read("start", 0., 0, 3600);
    if (period > 0 && l.start >= period)
        Invalid(layer.path + ".start", "start must be less than period");
    const auto space = layer.Text("space", "local");
    if (space != "local" && space != "at_trigger")
        Invalid(layer.path + ".space", "expected local or at_trigger");
    l.atTrigger = space == "at_trigger";

    const Fields emit(layer.Child("emit"), layer.path + ".emit",
        {"burst", "rate", "duration", "lifetime", "shape", "radius", "extent", "origin"});
    l.rate = emit.Read("rate", 0., 0, MaxCandidates);
    if (l.rate > 0 && l.rate < .001)
        Invalid(emit.path + ".rate", "use zero or at least 0.001 births per second");
    l.burst = emit.Read("burst", l.rate > 0 ? 0u : 1u, 0, MaxCandidates);
    if (!l.burst && !l.rate)
        Invalid(emit.path, "burst or rate must be positive");
    l.duration = emit.Read("duration", period > 0 ? period - l.start : 1., .001, 3600);
    if (l.rate > 0 && period > 0 && (l.start + l.duration > period + Epsilon || l.duration < .001 - Epsilon))
        Invalid(emit.path + ".duration", "rate emission must fit within one period (minimum duration 0.001 s)");
    emit.Range("lifetime", l.lifeMin, l.lifeMax, .001, 3600);
    const auto shape = emit.Text("shape", "point");
    if (shape == "ring") l.shape = EffectLayer::Shape::Ring;
    else if (shape == "sphere") l.shape = EffectLayer::Shape::Sphere;
    else if (shape == "box") l.shape = EffectLayer::Shape::Box;
    else if (shape != "point") Invalid(emit.path + ".shape", "expected point, ring, sphere or box");
    l.radius = emit.Read("radius", shape == "point" ? 0.f : 1.f, 0, 10000);
    emit.Vector("extent", l.extent, 0);
    emit.Vector("origin", l.origin);

    const Fields motion(layer.Child("motion"), layer.path + ".motion",
        {"direction", "speed", "cone", "acceleration", "drag", "orbit", "wobble", "frequency"});
    motion.Vector("direction", l.direction, -10000, true);
    motion.Range("speed", l.speedMin, l.speedMax, 0, 10000);
    l.cone = motion.Read("cone", 0.f, 0, 180);
    motion.Vector("acceleration", l.acceleration);
    l.drag = motion.Read("drag", 0.f, 0, 1000);
    l.orbit = motion.Read("orbit", 0.f, -36000, 36000);
    l.wobble = motion.Read("wobble", 0.f, 0, 10000);
    l.frequency = motion.Read("frequency", 1.f, 0, 1000);

    const Fields render(layer.Child("render"), layer.path + ".render",
        {"mode", "blend", "normal", "color", "end_color", "intensity", "aspect", "stretch",
         "angle", "spin", "mask", "columns", "rows", "scroll", "order"});
    const auto mode = render.Text("mode", "billboard");
    if (mode == "velocity") l.mode = EffectLayer::Mode::Velocity;
    else if (mode == "plane") l.mode = EffectLayer::Mode::Plane;
    else if (mode != "billboard") Invalid(render.path + ".mode", "expected billboard, velocity or plane");
    const auto blend = render.Text("blend", "add");
    if (blend != "add" && blend != "premultiplied")
        Invalid(render.path + ".blend", "expected add or premultiplied");
    l.additive = blend == "add";
    render.Vector("normal", l.normal, -10000, true);
    l.color = render.Color("color", l.color);
    l.endColor = render.Color("end_color", l.color);
    l.intensity = render.Read("intensity", 1.f, 0, 1024);
    l.aspect = render.Read("aspect", 1.f, .001, 1000);
    l.stretch = render.Read("stretch", 0.f, 0, 100);
    render.Range("angle", l.angleMin, l.angleMax, -36000, 36000);
    l.spin = render.Read("spin", 0.f, -36000, 36000);
    l.order = render.Read("order", 0, -32768, 32767);
    l.columns = render.Read("columns", 1u, 1, 256);
    l.rows = render.Read("rows", 1u, 1, 256);
    if (render.data.contains("scroll"))
    {
        const auto& scroll = render.data.at("scroll");
        if (!scroll.is_array() || scroll.size() != 2)
            Invalid(render.path + ".scroll", "expected [u, v] per second");
        l.scrollX = static_cast<float>(Number(scroll[0], render.path + ".scroll[0]", -1024, 1024));
        l.scrollY = static_cast<float>(Number(scroll[1], render.path + ".scroll[1]", -1024, 1024));
    }
    const Fields mask(render.Child("mask"), render.path + ".mask",
        {"graph", "recipe", "node", "file", "resolution", "seed", "channel"});
    CheckMask(mask, l.columns, l.rows);
    l.mask = mask.data;

    const Fields curves(layer.Child("curves"), layer.path + ".curves",
        {"diameter", "opacity", "brightness", "dissolve"});
    l.diameter = curves.Curve("diameter", 1.f, 10000);
    l.opacity = curves.Curve("opacity", 1.f, 1);
    l.brightness = curves.Curve("brightness", 1.f, 1024);
    l.dissolve = curves.Curve("dissolve", 0.f, 1);
    return l;
}

// Births at k/rate in [0, duration). Capping the stream by duration is
// independent of the lifetime window and is also needed when stop is set.
double RateCount(double duration, double rate)
{
    return std::ceil((std::max)(0., duration - Epsilon) * rate);
}

double LastOffset(const EffectLayer& l)
{
    return l.rate > 0 ? (RateCount(l.duration, l.rate) - 1) / l.rate : 0;
}

double LayerPeak(const EffectLayer& l, double period, size_t index)
{
    const auto regular = RateCount(l.duration, l.rate);
    if (period <= 0)
        return l.burst + (std::min)(regular, RateCount(l.lifeMax, l.rate));
    const auto last = LastOffset(l);
    if (last + l.lifeMax > period * MaxCycles + Epsilon)
        Invalid("definition.layers[" + std::to_string(index) + "].emit.lifetime",
            "at most 64 cycles may overlap, shorten lifetime or increase period");
    // A full period always contributes one burst and one regular stream. A residual
    // window can also straddle the seam, where the last-to-first gap can be shorter
    // than 1/rate (e.g. rate=2.5, period=1). Both maxima include the initial burst.
    const auto full = std::floor((l.lifeMax + Epsilon) / period);
    const auto remaining = l.lifeMax - full * period;
    double peak = full * (l.burst + regular);
    if (remaining > Epsilon)
    {
        const auto inside = RateCount(remaining, l.rate);
        const auto wrapped = 1 + RateCount(remaining - (period - last), l.rate);
        peak += l.burst + (std::min)(regular, (std::max)(inside, wrapped));
    }
    return peak;
}
} // namespace

bool CompileParticleEffect(const json& definition, ParticleEffectAsset& out, std::string& error)
try
{
    const Fields effect(definition, "definition", {"version", "id", "period", "layers"});
    if (effect.Read("version", 0, 1, 1) != 1)
        Invalid("definition.version", "expected integer 1");
    const auto name = effect.Text("id");
    if (name.size() > 128 || name.find_first_of("/\\") != std::string::npos)
        Invalid("definition.id", "expected an asset name of up to 128 bytes with no path separators");
    ParticleEffectAsset compiled;
    compiled.period = effect.Read("period", 0., 0, 3600);
    if (compiled.period > 0 && compiled.period < .001)
        Invalid("definition.period", "expected zero or a period of at least 0.001 s");
    const auto& layers = effect.Child("layers");
    if (!layers.is_array() || layers.empty() || layers.size() > MaxLayers)
        Invalid("definition.layers", "expected 1..64 named layers");
    std::set<unsigned> salts;
    for (size_t i = 0; i < layers.size(); ++i)
    {
        auto l = ReadLayer(layers[i], i, compiled.period);
        if (!salts.insert(l.salt).second)
            Invalid("definition.layers[" + std::to_string(i) + "].id", "duplicate or colliding layer id " + l.id);
        const auto total = compiled.peakCandidates + LayerPeak(l, compiled.period, i);
        if (total > MaxCandidates)
            Invalid("definition.layers[" + std::to_string(i) + "].emit",
                "effect exceeds 65536 simultaneous candidates, reduce emission or maximum lifetime");
        compiled.peakCandidates = static_cast<unsigned>(total);
        compiled.layers.push_back(std::move(l));
    }
    compiled.definition = definition;
    out = std::move(compiled);
    error.clear();
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

std::vector<EffectBirthRange> EffectBirths(const EffectLayer& l, double period, double time, double stop)
{
    std::vector<EffectBirthRange> out;
    if (!std::isfinite(time) || !std::isfinite(stop) || time < 0)
        return out;
    const auto end = stop < 0 ? time : (std::min)(time, stop);
    const auto begin = time - l.lifeMax;
    if (end + Epsilon < l.start || end <= begin)
        return out;
    const auto latest = period > 0 ? std::floor((end - l.start + Epsilon) / period) : 0.;
    if (latest < 0 || latest > static_cast<double>((std::numeric_limits<std::uint64_t>::max)() / 2))
        return out;
    // Only visit cycles whose last birth may still be alive. No work grows with
    // elapsed playback time, and stopping never changes the surviving ordinals.
    const auto earliest = period > 0 ? (std::max)(0.,
        1 + std::floor((begin - l.start - LastOffset(l) + Epsilon) / period)) : 0.;
    if (earliest > latest)
        return out;
    const auto regular = RateCount(l.duration, l.rate);
    for (auto cycle = static_cast<std::uint64_t>(earliest); cycle <= static_cast<std::uint64_t>(latest); ++cycle)
    {
        const double start = l.start + static_cast<double>(cycle) * period;
        const auto age = static_cast<float>((std::max)(0., time - start));
        if (l.burst && start > begin + Epsilon && start <= end + Epsilon)
            out.push_back({static_cast<unsigned>(cycle), 0, l.burst, age, 0});
        if (!regular)
            continue;
        const auto first = (std::max)(0., 1 + std::floor((begin - start + Epsilon) * l.rate));
        const auto past = (std::min)(regular, 1 + std::floor((end - start + Epsilon) * l.rate));
        if (first < past)
        {
            const auto firstAge = (std::max)(0., time - start - first / l.rate);
            out.push_back({static_cast<unsigned>(cycle), l.burst + static_cast<unsigned>(first),
                static_cast<unsigned>(past - first), static_cast<float>(firstAge), static_cast<float>(1 / l.rate)});
        }
    }
    return out;
}

json ParticleEffectSchema()
{
    return json::parse(R"json({
        "version":1, "component":"ParticleEffect", "ticks_per_second":60,
        "units":"seconds, metres, degrees, Z up; curves use normalized age",
        "module_names":["effect","layer","emit","motion","render","mask","curves"],
        "limits":{"layers":64,"curve_keys":8,"overlapping_cycles":64,"peak_candidates":65536,
                  "peak_estimate":"sum of independent candidate peaks at maximum lifetime"},
        "example":{"version":1,"layers":[{"id":"sparks","space":"at_trigger",
            "emit":{"burst":24,"lifetime":[0.25,0.6]},
            "motion":{"speed":[1,4],"direction":[0,0,1],"cone":65,"acceleration":[0,0,-9.8]},
            "render":{"mode":"velocity","blend":"add","color":"#FFAC42","intensity":4,"stretch":0.05},
            "curves":{"diameter":0.035,"opacity":[[0,1],[0.7,1],[1,0]]}}]},
        "modules":{
            "effect":{"version":"required integer 1","id":"optional, must match define_effect.name",
                "period":"0 (one shot) or 0.001..3600; loops keep live particles from earlier cycles",
                "layers":"1..64 named layers. Use separate layers for bursts at different start times."},
            "layer":{"id":"required unique stable string, 1..128 bytes",
                "start":"0..3600, default 0; before period if looping","space":"local (default) or at_trigger",
                "emit":"emission settings","motion":"analytic motion","render":"quad and material","curves":"lifetime curves"},
            "emit":{"burst":"integer 0..65536 at start; default 1, or 0 if rate > 0",
                "rate":"0 (default) or 0.001..65536/s. Also emits at start, then every 1/rate within duration (end excluded)",
                "duration":"0.001..3600, default 1 or period-start, rate window must fit period",
                "lifetime":"0.001..3600, number or [min,max], default 1",
                "shape":"point (default), ring, sphere or box","origin":"XYZ default [0,0,0], +/-10000",
                "radius":"0..10000 for ring and sphere, default 1","extent":"box half extents 0..10000, default [1,1,1]"},
            "motion":{"direction":"nonzero XYZ, default [0,0,1]","speed":"0..10000 m/s or [min,max], default 0",
                "cone":"half-angle 0..180, default 0","acceleration":"XYZ +/-10000 m/s^2, default [0,0,0]",
                "drag":"0..1000/s, default 0","orbit":"around direction, +/-36000 degrees/s, default 0",
                "wobble":"0..10000 metres, default 0","frequency":"0..1000 Hz, default 1"},
            "render":{"mode":"billboard (default), velocity or plane","blend":"add (default) or premultiplied",
                "normal":"plane normal, default [0,0,1]","color":"sRGB #RRGGBB[AA] or linear RGB[A] array 0..1, default white",
                "end_color":"default color","intensity":"0..1024, default 1","aspect":"width/height 0.001..1000, default 1",
                "stretch":"0..100 s times projected velocity, default 0","angle":"degrees +/-36000 or [min,max], default 0",
                "spin":"degrees/s +/-36000, default 0","mask":"mask object, default soft disc",
                "columns":"atlas columns 1..256, default 1","rows":"atlas rows 1..256, default 1",
                "scroll":"UV/s +/-1024, default [0,0]","order":"integer -32768..32767, default 0"},
            "mask":{"source":"choose exactly one of recipe, graph, file","recipe":["energy","fire","clouds","lightning"],
                "graph":"inline TextureGraph, 1..64 nodes, no unbound inputs","node":"optional graph or recipe output",
                "file":"package-relative .png under assets/demos","channel":"r,g,b,a,rgba; default r for generated, rgba for file",
                "seed":"uint32 generator seed independent of effect seed, default 0",
                "resolution":"generated square side 1..1024, divisible by atlas columns and rows, default 128"},
            "curves":{"format":"scalar or 1..8 linear [age,value] keys; age 0..1 strictly increasing, endpoints held",
                "diameter":"full width 0..10000, default 1","opacity":"0..1, default 1",
                "brightness":"0..1024, default 1","dissolve":"0..1, default 0"}
        }
    })json");
}
} // namespace Aurora
