#include "Core/stdheader.h"
#include "TexturePlan.h"
#include "TextureGraphSchema.h"
#include "tinygltf/json.hpp"

#include <atomic>
#include <cmath>
#include <fstream>
#include <set>
#include <sstream>

namespace Aurora
{
using Json = nlohmann::json;
using namespace TextureGen;

struct TextureGraph::Data::Description
{
    Json nodes = Json::object();
    std::string output;
};

struct TextureGraph::Spec
{
    std::string op;
    Json fields;
};

TextureGraph::TextureGraph() : data_(std::make_shared<Data>())
{
    data_->description = std::make_shared<Data::Description>();
}

const std::string& TextureGraph::Ref(const Node& node) const
{
    if (node.owner_.lock() != data_)
        throw std::invalid_argument("invalid or foreign texture node");
    return node.name_;
}

TextureGraph::Node TextureGraph::Append(Spec spec)
{
    auto& nodes = data_->description->nodes;
    Node node;
    node.owner_ = data_;
    size_t suffix = nodes.size();
    do
    {
        node.name_ = spec.op + std::to_string(suffix++);
    } while (nodes.contains(node.name_));
    spec.fields["op"] = spec.op;
    nodes[node.name_] = std::move(spec.fields);
    data_->plans[0].reset();
    data_->plans[1].reset();
    return node;
}

void TextureGraph::Output(Node node)
{
    data_->description->output = Ref(node);
    data_->plans[0].reset();
    data_->plans[1].reset();
}

TextureGraph::Node TextureGraph::Input(const std::string& slot) { return Append({"Input", {{"slot", slot}}}); }
TextureGraph::Node TextureGraph::Noise(int f, unsigned seed)
{
    return Append({"Noise", {{"frequency", f}, {"offset", seed}}});
}
TextureGraph::Node TextureGraph::FBM(int octaves, float gain, int f, unsigned seed)
{
    return Append({"FBM", {{"octaves", octaves}, {"gain", gain}, {"frequency", f}, {"offset", seed}}});
}
TextureGraph::Node TextureGraph::Voronoi(int f, float jitter, bool edges, unsigned seed)
{
    return Append({"Voronoi", {{"frequency", f}, {"jitter", jitter}, {"edges", edges}, {"offset", seed}}});
}
TextureGraph::Node TextureGraph::Gradient(float scale, bool vertical)
{
    return Append({"Gradient", {{"scale", scale}, {"vertical", vertical}}});
}
TextureGraph::Node TextureGraph::Stripes(int x, int y) { return Append({"Stripes", {{"x", x}, {"y", y}}}); }
TextureGraph::Node TextureGraph::Tile(int columns, int rows, float gap, float stagger)
{
    return Append({"Tile", {{"columns", columns}, {"rows", rows}, {"gap", gap}, {"stagger", stagger}}});
}
TextureGraph::Node TextureGraph::Shape(TextureShape shape, float radius, float width)
{
    return Append({"Shape",
                   {{"shape", std::array<const char*, 3>{"ring", "line", "box"}.at(size_t(shape))},
                    {"radius", radius},
                    {"width", width}}});
}
TextureGraph::Node TextureGraph::Scatter(int f, float radius, float stretch, float angle, unsigned seed)
{
    return Append(
        {"Scatter", {{"frequency", f}, {"radius", radius}, {"stretch", stretch}, {"angle", angle}, {"offset", seed}}});
}
TextureGraph::Node TextureGraph::Warp(Node source, Node field, float x, float y)
{
    return Append({"Warp", {{"source", Ref(source)}, {"field", Ref(field)}, {"x", x}, {"y", y}}});
}
TextureGraph::Node TextureGraph::Transform(Node source, float sx, float sy, float dx, float dy)
{
    return Append({"Transform", {{"source", Ref(source)}, {"sx", sx}, {"sy", sy}, {"dx", dx}, {"dy", dy}}});
}
TextureGraph::Node TextureGraph::Levels(Node source, float low, float high, float exponent)
{
    return Append({"Levels", {{"source", Ref(source)}, {"low", low}, {"high", high}, {"exponent", exponent}}});
}
TextureGraph::Node TextureGraph::GradientMap(Node source, const std::vector<std::string>& colors)
{
    return Append({"GradientMap", {{"source", Ref(source)}, {"colors", colors}}});
}
TextureGraph::Node TextureGraph::Invert(Node source) { return Append({"Invert", {{"source", Ref(source)}}}); }
TextureGraph::Node TextureGraph::Channel(Node source, unsigned channel)
{
    return Append({"Channel", {{"source", Ref(source)}, {"channel", channel}}});
}
TextureGraph::Node TextureGraph::Blend(Node base, Node layer, Node mask, float strength, TextureBlend mode)
{
    Spec spec{"Blend",
              {{"base", Ref(base)},
               {"layer", Ref(layer)},
               {"strength", strength},
               {"mode", std::array<const char*, 3>{"mix", "add", "multiply"}.at(size_t(mode))}}};
    if (!mask.name_.empty())
        spec.fields["mask"] = Ref(mask);
    return Append(std::move(spec));
}
TextureGraph::Node TextureGraph::Add(Node a, Node b, float strength)
{
    return Blend(a, b, {}, strength, TextureBlend::Add);
}
TextureGraph::Node TextureGraph::Multiply(Node a, Node b, float strength)
{
    return Blend(a, b, {}, strength, TextureBlend::Multiply);
}
TextureGraph::Node TextureGraph::NormalFromHeight(Node source, float strength, bool unorm, bool flipY)
{
    return Append({"NormalFromHeight",
                   {{"source", Ref(source)},
                    {"strength", strength},
                    {"mode", unorm ? "tangent_unorm" : "tangent_signed"},
                    {"flip_y", flipY}}});
}

TextureGraph TextureGraph::FromJson(const std::string& text)
{
    std::vector<std::set<std::string>> keys;
    auto root =
        Json::parse(text,
                    [&](int depth, Json::parse_event_t event, Json& value)
                    {
                        if (depth > 16)
                            throw std::invalid_argument("texture graph JSON is too deeply nested");
                        if (event == Json::parse_event_t::object_start)
                            keys.emplace_back();
                        if (event == Json::parse_event_t::object_end)
                            keys.pop_back();
                        if (event == Json::parse_event_t::key && !keys.back().insert(value.get<std::string>()).second)
                            throw std::invalid_argument("duplicate texture graph key: " + value.dump());
                        return true;
                    });
    if (!root.is_object() || root.size() != 2 || !root.at("nodes").is_object())
        throw std::invalid_argument("expected texture graph with nodes and output");
    TextureGraph graph;
    graph.data_->description->nodes = std::move(root.at("nodes"));
    graph.data_->description->output = root.at("output").get<std::string>();
    graph.Validate();
    return graph;
}

TextureGraph TextureGraph::Load(const std::filesystem::path& file)
{
    std::ifstream stream(file, std::ios::binary);
    if (!stream)
        throw std::runtime_error("cannot open " + file.u8string());
    std::ostringstream text;
    text << stream.rdbuf();
    return FromJson(text.str());
}

std::string TextureGraph::ToJson() const
{
    Validate();
    return Json{{"nodes", data_->description->nodes}, {"output", data_->description->output}}.dump(2);
}

size_t TextureGraph::Validate(bool tileable) const
{
    const auto& steps = data_->Compile(tileable).steps;
    return std::count_if(steps.begin(), steps.end(), [](const Step& s) { return s.params.op != Op::Input; });
}

std::vector<std::string> TextureGraph::RequiredInputs() const
{
    std::set<std::string> slots;
    for (const auto& step : data_->Compile(false).steps)
        if (step.params.op == Op::Input)
            slots.insert(step.slot);
    return {slots.begin(), slots.end()};
}

const std::string& TextureGraph::OutputName() const { return data_->description->output; }
bool TextureGraph::IsScalarOutput() const { return data_->Compile(false).steps.back().scalar; }

bool TextureGraph::IsSignedNormalOutput() const
{
    const auto& p = data_->Compile(false).steps.back().params;
    return p.op == Op::NormalFromHeight && p.mode == 0;
}

namespace
{
void ColorStop(const std::string& code, float* out)
{
    if ((code.size() != 7 && code.size() != 9) || code[0] != '#' ||
        code.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos)
        throw std::invalid_argument("expected #RRGGBB or #RRGGBBAA");
    out[3] = 1;
    for (size_t i = 0; i < (code.size() - 1) / 2; ++i)
    {
        float c = std::stoul(code.substr(1 + 2 * i, 2), nullptr, 16) / 255.0f;
        out[i] = i == 3 ? c : (c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f));
    }
}

// Decode both front ends here so defaults, validation and the GPU ABI cannot diverge.
void Decode(const Json& node, Step& step, const std::vector<Step>& steps, bool tileable, Json* parameters = nullptr)
{
    auto& u = step.params;
    auto& p = u.p;
    std::set<std::string> fields{"op"};
    const auto op = node.at("op").get<std::string>();
    auto number = [&](const char* key, double fallback, double lo, double hi, bool integral = false)
    {
        fields.insert(key);
        if (parameters)
            (*parameters)[key] = {{"type", integral ? "integer" : "number"}, {"default", fallback},
                                  {"minimum", lo}, {"maximum", hi}};
        if (node.contains(key) && !node.at(key).is_number())
            throw std::invalid_argument(key);
        double x = node.value(key, fallback);
        if (!std::isfinite(x) || x < lo || x > hi || (integral && std::floor(x) != x))
            throw std::invalid_argument(std::string("invalid parameter ") + key);
        return static_cast<float>(x);
    };
    auto flag = [&](const char* key)
    {
        fields.insert(key);
        if (parameters)
            (*parameters)[key] = {{"type", "boolean"}, {"default", false}};
        if (node.contains(key) && !node.at(key).is_boolean())
            throw std::invalid_argument(key);
        return node.value(key, false);
    };
    auto choice = [&](const char* key, std::initializer_list<std::string> names)
    {
        fields.insert(key);
        if (parameters)
            (*parameters)[key] = {{"type", "string"}, {"default", *names.begin()}, {"enum", std::vector<std::string>(names)}};
        auto name = node.value(key, *names.begin());
        auto it = std::find(names.begin(), names.end(), name);
        if (it == names.end())
            throw std::invalid_argument(key);
        return static_cast<unsigned>(it - names.begin());
    };
    auto ref = [&](const char* key)
    {
        fields.insert(key);
        if (parameters)
            (*parameters)[key] = {{"type", "node"}, {"required", std::string(key) != "mask"}};
        auto id = node.at(key).get<std::string>();
        auto it = std::find_if(steps.begin(), steps.end(), [&](const Step& s) { return s.name == id; });
        if (it == steps.end())
            throw std::invalid_argument("missing input " + id);
        step.sources.push_back(static_cast<size_t>(it - steps.begin()));
        return it->scalar;
    };
    u.tileable = tileable;
    step.scalar = true;
    if (op == "Input")
    {
        u.op = Op::Input;
        fields.insert("slot");
        if (parameters)
            (*parameters)["slot"] = {{"type", "string"}, {"required", true}, {"minLength", 1}};
        step.slot = node.at("slot").get<std::string>();
        if (step.slot.empty())
            throw std::invalid_argument("empty slot");
        step.scalar = false;
    }
    else if (op == "Constant")
    {
        u.op = Op::Constant;
        fields.insert("value");
        if (parameters)
            (*parameters)["value"] = {{"type", {"number", "array", "string"}}, {"required", true}};
        const auto& v = node.at("value");
        auto component = [](const Json& value) {
            if (!value.is_number() || !std::isfinite(value.get<float>()) || std::abs(value.get<float>()) > 65504)
                throw std::invalid_argument("invalid constant value");
            return value.get<float>();
        };
        step.scalar = v.is_number();
        if (step.scalar)
        {
            u.colors[0][0] = u.colors[0][1] = u.colors[0][2] = component(v);
            u.colors[0][3] = 1;
        }
        else if (v.is_string())
            ColorStop(v.get<std::string>(), u.colors[0]);
        else if (v.is_array() && (v.size() == 3 || v.size() == 4))
        {
            u.colors[0][3] = 1;
            for (size_t i = 0; i < v.size(); ++i)
                u.colors[0][i] = component(v[i]);
        }
        else
            throw std::invalid_argument("expected number, RGB(A), or sRGB hex");
    }
    else if (op == "Remap")
    {
        u.op = Op::Ramp;
        ref("source");
        p[0] = number("min", 0, -65504, 65504);
        p[1] = number("max", 1, -65504, 65504);
    }
    else if (op == "Noise" || op == "FBM" || op == "Voronoi" || op == "Scatter")
    {
        p[0] = number("frequency", 4, 1, 16384, true);
        fields.insert("offset");
        if (parameters)
            (*parameters)["offset"] = {{"type", "integer"}, {"default", 0}, {"minimum", 0}, {"maximum", UINT32_MAX}};
        if (node.contains("offset") &&
            (!node.at("offset").is_number_unsigned() || node.at("offset").get<uint64_t>() > UINT32_MAX))
            throw std::invalid_argument("offset");
        u.seed = node.value("offset", 0u);
        if (op == "Noise")
            u.op = Op::Noise;
        if (op == "FBM")
        {
            u.op = Op::FBM;
            p[1] = number("octaves", 5, 1, 12, true);
            p[2] = number("gain", 0.5, 0, 1);
        }
        if (op == "Voronoi")
        {
            u.op = Op::Voronoi;
            p[1] = number("jitter", 1, 0, 1);
            u.mode = flag("edges");
        }
        if (op == "Scatter")
        {
            u.op = Op::Scatter;
            p[1] = number("radius", 0.1, 0.001, 1);
            p[2] = number("stretch", 1, 0.01, 128);
            p[3] = number("angle", 0, -360, 360);
            if (p[1] * p[2] > 1.0001f)
                throw std::invalid_argument("scatter extends beyond adjacent cells");
        }
    }
    else if (op == "Gradient")
    {
        u.op = Op::Gradient;
        u.mode = flag("vertical");
        p[0] = number("scale", 1, 0, 100);
        if (tileable)
            throw std::invalid_argument("a linear gradient is not periodic");
    }
    else if (op == "Stripes")
    {
        u.op = Op::Stripes;
        p[0] = number("x", 8, -8192, 8192, true);
        p[1] = number("y", 0, -8192, 8192, true);
    }
    else if (op == "Tile")
    {
        u.op = Op::Tile;
        p[0] = number("columns", 8, 1, 4096, true);
        p[1] = number("rows", 8, 1, 4096, true);
        p[2] = number("gap", 0.03, 0, 0.45);
        p[3] = number("stagger", 0.5, 0, 1);
        if (tileable && int(p[1]) % 2 && p[3] != 0)
            throw std::invalid_argument("staggered tile requires even rows");
    }
    else if (op == "Shape")
    {
        u.op = Op::Shape;
        u.mode = choice("shape", {"ring", "line", "box"});
        p[0] = number("radius", 0.3, 0, 1);
        p[1] = number("width", 0.05, 0.0001, 1);
    }
    else if (op == "Warp" || op == "Transform" || op == "Levels" || op == "Invert" || op == "GradientMap" ||
             op == "Channel" || op == "NormalFromHeight")
    {
        step.scalar = ref("source");
        if (op == "Warp")
        {
            u.op = Op::Warp;
            ref("field");
            p[0] = number("x", 0.1, -16, 16);
            p[1] = number("y", 0, -16, 16);
        }
        if (op == "Transform")
        {
            u.op = Op::Transform;
            p[0] = number("sx", 1, -128, 128, tileable);
            p[1] = number("sy", 1, -128, 128, tileable);
            p[2] = number("dx", 0, -128, 128);
            p[3] = number("dy", 0, -128, 128);
        }
        if (op == "Levels")
        {
            u.op = Op::Levels;
            p[0] = number("low", 0, -65504, 65504);
            p[1] = number("high", 1, -65504, 65504);
            p[2] = number("exponent", 1, 0.001, 64);
            if (p[1] <= p[0])
                throw std::invalid_argument("high must exceed low");
        }
        if (op == "Invert")
            u.op = Op::Invert;
        if (op == "Channel")
        {
            u.op = Op::Channel;
            u.mode = static_cast<unsigned>(number("channel", 0, 0, 3, true));
            step.scalar = true;
        }
        if (op == "NormalFromHeight")
        {
            u.op = Op::NormalFromHeight;
            p[0] = number("strength", 2.0, 0.0, 64.0);
            u.mode = choice("mode", {"tangent_signed", "tangent_unorm"});
            p[1] = flag("flip_y") ? 1.0f : 0.0f;
            step.scalar = false;
        }
        if (op == "GradientMap")
        {
            u.op = Op::GradientMap;
            fields.insert("colors");
            if (parameters)
                (*parameters)["colors"] = {{"type", "array"}, {"required", true}, {"minItems", 2}, {"maxItems", 4},
                    {"items", {{"type", "string"}, {"pattern", "^#[0-9a-fA-F]{6}([0-9a-fA-F]{2})?$"}}}};
            auto& colors = node.at("colors");
            if (!colors.is_array() || colors.size() < 2 || colors.size() > 4)
                throw std::invalid_argument("expected 2 to 4 colors");
            for (const auto& c : colors)
                ColorStop(c.get<std::string>(), u.colors[u.stops++]);
            step.scalar = false;
        }
    }
    else if (op == "Blend" || op == "Multiply" || op == "Add")
    {
        u.op = Op::Blend;
        bool a = ref("base"), b = ref("layer");
        step.scalar = a && b;
        if (node.contains("mask"))
        {
            ref("mask");
            u.hasMask = 1;
        }
        u.mode = op == "Blend" ? choice("mode", {"mix", "add", "multiply"}) : (op == "Add" ? 1 : 2);
        p[0] = number("strength", 1, 0, 1);
    }
    else
        throw std::invalid_argument("unknown operator " + op);
    for (auto it = node.begin(); it != node.end(); ++it)
        if (!fields.count(it.key()))
            throw std::invalid_argument("unknown field " + it.key());
}
} // namespace

Json DescribeTextureOperators(bool full, const std::string& filter)
{
    static constexpr const char* ops[] = {"Input", "Noise", "FBM", "Voronoi", "Gradient", "Stripes",
        "Tile", "Shape", "Scatter", "Warp", "Transform", "Levels", "GradientMap", "Invert", "Blend",
        "Add", "Multiply", "Channel", "NormalFromHeight", "Constant", "Remap"};
    if (filter.empty() && !full)
        return Json(ops);
    Json result = Json::object();
    for (const std::string op : ops)
    {
        if (!filter.empty() && op != filter)
            continue;
        // Decode an example, collecting numeric limits, enums and defaults from the validation path.
        Json n = {{"op", op}};
        Json nodes = Json::object();
        std::vector<Step> dependencies;
        if (op == "Input")
            n["slot"] = "metal";
        else if (op == "Constant")
            n["value"] = .5;
        else if (op == "Blend" || op == "Add" || op == "Multiply")
        {
            n["base"] = "noise";
            n["layer"] = "stripes";
            n["mask"] = "noise";
            nodes["noise"] = {{"op", "Noise"}};
            nodes["stripes"] = {{"op", "Stripes"}};
        }
        else if (op == "Warp" || op == "Transform" || op == "Levels" || op == "GradientMap" ||
                 op == "Invert" || op == "Channel" || op == "NormalFromHeight" || op == "Remap")
        {
            n["source"] = "noise";
            nodes["noise"] = {{"op", "Noise"}};
            if (op == "Warp")
                n["field"] = "noise";
            if (op == "GradientMap")
                n["colors"] = {"#293a27", "#d3d7c4"};
        }
        for (auto it = nodes.begin(); it != nodes.end(); ++it)
            dependencies.emplace_back().name = it.key();
        Step step;
        Json& info = result[op];
        Decode(n, step, dependencies, false, &info["parameters"]);
        nodes["sample"] = n;
        if (op == "Input")
        {
            nodes["out"] = {{"op", "Channel"}, {"source", "sample"}};
            info["constraint"] = "Requires an external 2D texture. Cannot be the output.";
        }
        if (op == "Gradient") info["constraint"] = "Requires tileable=false.";
        if (op == "Tile") info["constraint"] = "When tileable, stagger requires even rows.";
        if (op == "Transform") info["constraint"] = "When tileable, sx and sy must be integers.";
        if (op == "Scatter") info["constraint"] = "radius * stretch <= 1.0001";
        if (op == "Levels") info["constraint"] = "high > low";
        info["example"] = {{"nodes", std::move(nodes)}, {"output", op == "Input" ? "out" : "sample"}};
    }
    if (result.empty())
        throw std::invalid_argument("Unknown texture operator: " + filter);
    return result;
}

Plan TextureGen::CompileGraph(const Json& nodes, const std::map<std::string, std::string>& roots, bool tileable,
                               size_t limit,bool strictTypes)
{
    Plan plan;
    if (!nodes.is_object() || nodes.empty() || nodes.size() > limit || roots.empty())
        throw std::invalid_argument("expected one or more outputs and 1 to " + std::to_string(limit) + " texture nodes");
    std::set<std::string> visiting, done;
    auto& steps = plan.steps;
    steps.reserve(nodes.size());
    auto visit = [&](auto&& self, const std::string& id) -> void
    {
        if (done.count(id))
            return;
        if (id.empty() || !nodes.contains(id))
            throw std::invalid_argument("unknown texture node '" + id + "'");
        if (!visiting.insert(id).second)
            throw std::invalid_argument("cycle at texture node " + id);
        if (visiting.size() > 192)
            throw std::invalid_argument("texture dependency depth exceeds 192 at "+id);
        const auto& node = nodes.at(id);
        for (auto key : {"source", "field", "base", "layer", "mask"})
            if (node.contains(key) && node.at(key).is_string())
                self(self, node.at(key).get<std::string>());
        Step step;
        step.name = id;
        try
        {
            Decode(node, step, steps, tileable);
            step.unresolved=step.params.op==Op::Input;
            ResolveType(step,[&](size_t i) -> const Step& {return steps.at(i);},strictTypes);
        }
        catch (const std::exception& e)
        {
            throw std::invalid_argument(id + ": " + e.what());
        }
        visiting.erase(id);
        done.insert(id);
        steps.push_back(std::move(step));
    };
    for (const auto& entry : roots)
    {
        const auto& id = entry.second;
        visit(visit, id);
        const auto root = std::find_if(steps.begin(), steps.end(), [&](auto& step){return step.name == id;});
        plan.roots.emplace(entry.first, size_t(root - steps.begin()));
    }
    const size_t active = steps.size();
    // Check unused declarations for typos and cycles, but never schedule them.
    for (auto it = nodes.begin(); it != nodes.end(); ++it)
        visit(visit, it.key());
    steps.resize(active);
    Json used = Json::object();
    for (size_t i = 0; i < active; ++i)
    {
        used[steps[i].name] = nodes.at(steps[i].name);
        for (size_t input : steps[i].sources)
            steps[input].lastRead = i;
    }
    plan.key = Json{{"nodes", used}, {"outputs", roots}}.dump();
    return plan;
}

const Plan& TextureGraph::Data::Compile(bool tileable) const
{
    // Shared, read-only graphs can be validated from independent scene jobs.
    auto& slot = plans[tileable];
    auto current = std::atomic_load(&slot);
    if (!current)
    {
        std::shared_ptr<const Plan> built = std::make_shared<Plan>(
            CompileGraph(description->nodes, {{"output", description->output}}, tileable));
        if (built->steps.back().params.op == Op::Input)
            throw std::invalid_argument("output must be a generated texture");
        if (std::atomic_compare_exchange_strong(&slot, &current, built))
            current = std::move(built);
    }
    return *current;
}
} // namespace Aurora
