#include "Motion/MotionDetail.h"
#include "Core/AgentTypes.h"
#include "Scene/Scene.h"
#include <algorithm>

namespace Aurora::Motion
{
namespace
{
std::string Name(const Json& j, const char* key)
{
    const auto s = j.at(key).get<std::string>();
    Require(!s.empty() && s.size() <= 256, std::string("bad ") + key);
    return s;
}
std::string Identity(const SceneNode& root)
{
    auto* prefab = root.GetComponent<PrefabInstance>();
    auto* assembly = prefab ? prefab->LastBuild() : nullptr;
    if (assembly && assembly->sourceId && assembly->placements.size() == 1)
        return "placement/" + std::to_string(assembly->sourceId) + "/" + assembly->placements.front().id;
    return "actor/" + std::to_string(root.Id());
}
Plan ForNode(const SceneNode& root, const Json& definition)
{
    auto* prefab = root.GetComponent<PrefabInstance>();
    Require(prefab && prefab->LastBuild() && prefab->LastBuild()->single,
            "bind_motion requires a single prefab, extract it first");
    Require(Uniform(root.WorldScale()) && Uniform(prefab->LastBuild()->placement.GetScale()),
            root.Path() + ": positive uniform scale required");
    auto p = Compile(definition, prefab->LastBuild());
    if (p.gait.enabled)
    {
        auto spawn = Compose(prefab->LastBuild()->placement, root.WorldTransform());
        Require(std::abs(spawn.GetScale().x - 1) <= .0001f && spawn.UpDir().z >= .9999f,
                "quadruped spawn must have unit scale and Z up");
    }
    Require(p.prefab == prefab->asset, "motion rig does not match prefab " + prefab->asset);
    return p;
}
} // namespace

Plan Compile(const Json& def, const PrefabAssembly* a)
{
    Fields(def, {"schema_version", "rig", "controls", "drivers", "events", "quadruped"});
    Require(def.at("schema_version") == 1, "unsupported motion schema");
    Plan p;
    Fields(def.at("rig"), {"prefab"});
    p.prefab = Name(def.at("rig"), "prefab");
    auto controls = def.value("controls", Json::object());
    Require(controls.is_object() && controls.size() <= 128, "expected up to 128 controls");
    for (auto it = controls.begin(); it != controls.end(); ++it)
    {
        const auto& c = it.value();
        Fields(c, {"type", "range", "default"});
        const auto& r = c.at("range");
        Require(!it.key().empty() && c.value("type", "float") == "float" && r.is_array() && r.size() == 2,
                "invalid control " + it.key());
        const float lo = Scalar(r[0], "min"), hi = Scalar(r[1], "max");
        Require(lo < hi, "empty control range");
        p.controls.emplace(it.key(), Control{lo, hi, Number(c, "default", lo, lo, hi)});
    }
    auto drivers = def.value("drivers", Json::array());
    Require(drivers.is_array() && drivers.size() <= 128, "expected up to 128 drivers");
    std::set<std::string> ids, paths;
    std::set<size_t> writers;
    for (auto& j : drivers)
    {
        Fields(j, {"id", "joint", "input", "map_deg", "map_m", "curve", "response", "collision"});
        Driver d;
        d.id = Name(j, "id");
        d.path = Name(j, "joint");
        d.input = Name(j, "input");
        Require(ids.insert(d.id).second && paths.insert(d.path).second, "duplicate driver or joint writer: " + d.id);
        Require(p.controls.count(d.input) != 0, "missing control: " + d.input);
        d.slider = j.contains("map_m");
        Require(d.slider != j.contains("map_deg"), "one of map_deg or map_m is required");
        const auto& endpoints = j.at(d.slider ? "map_m" : "map_deg");
        Require(endpoints.is_array() && endpoints.size() == 2, "expected two endpoints");
        d.from = Scalar(endpoints[0], "from");
        d.to = Scalar(endpoints[1], "to");
        if (j.contains("curve"))
        {
            const auto& curve = j.at("curve");
            Require(curve.is_array() && curve.size() >= 2 && curve.size() <= 64,
                    "expected 2..64 normalized curve points");
            for (const auto& point : curve)
            {
                Require(point.is_array() && point.size() == 2, "expected [x,y]");
                auto t = Scalar(point.at(0), "x", 0, 1);
                Require(d.curve.empty() || t > d.curve.back().first, "curve times must increase");
                d.curve.emplace_back(t, Scalar(point.at(1), "y", 0, 1));
            }
            Require(d.curve.front().first == 0 && d.curve.back().first == 1, "curve must cover [0,1]");
        }
        auto r = j.value("response", Json::object());
        Fields(r, {"type", "duration_s", "frequency_hz", "damping_ratio", "max_speed_deg_s", "max_speed_m_s"});
        auto type = r.value("type", "spring");
        Require(type == "linear" || type == "smooth" || type == "spring", "unknown response");
        if (type == "linear")
            d.response = Driver::Response::Linear;
        if (type == "smooth")
            d.response = Driver::Response::Smooth;
        Require(!r.contains(d.slider ? "max_speed_deg_s" : "max_speed_m_s"), d.path + ": wrong speed unit");
        d.duration = Number(r, "duration_s", .5f, 0, 600);
        d.frequency = Number(r, "frequency_hz", 2.5f, .01f, 60);
        d.damping = Number(r, "damping_ratio", 1, 0, 10);
        d.speed = Number(r, d.slider ? "max_speed_m_s" : "max_speed_deg_s", d.slider ? 2.f : 120.f, .001f,
                         d.slider ? 100.f : 3600.f);
        if (j.contains("collision"))
        {
            const auto& collision = j.at("collision");
            Fields(collision, {"motion", "on_block"});
            Require(collision.at("motion") == "kinematic" &&
                        collision.value("on_block", "hold_and_resume") == "hold_and_resume",
                    d.id + ": expected kinematic hold_and_resume");
            d.collision = true;
        }
        if (a)
        {
            auto it = a->jointIndices.find(d.path);
            Require(it != a->jointIndices.end() && it->second != 0, "unknown joint: " + d.path);
            d.joint = it->second;
            const auto& joint = a->rig[d.joint];
            Require(writers.insert(d.joint).second && d.slider == joint.slider &&
                        std::min(d.from, d.to) >= joint.minimum && std::max(d.from, d.to) <= joint.maximum,
                    d.path + ": incompatible type, range or writer");
            for (size_t n = 0; n < a->outputs.size(); ++n)
            {
                auto& o = a->outputs[n];
                if (!o.proxy || o.joint != d.joint)
                    continue;
                Require(d.collision, d.path + ": moving a collider requires a kinematic driver");
                d.proxies.push_back(n);
            }
            Require(!d.collision || !d.proxies.empty(), d.path + ": missing collision proxy");
            if (d.collision)
                for (auto& proxy : a->proxies)
                    if (proxy.owner == d.path)
                        Require(proxy.collider.at("mode") == "box" && !proxy.collider.value("is_trigger", false),
                                d.path + ": door requires solid box proxies");
        }
        p.drivers.push_back(std::move(d));
    }
    auto events = def.value("events", Json::array());
    Require(events.is_array() && events.size() <= 128, "expected up to 128 events");
    std::set<std::string> eventIds;
    for (auto& j : events)
    {
        Fields(j, {"id", "source", "when", "cue", "anchor", "enter_deg", "rearm_deg", "max_speed_deg_s", "enter_m",
                   "rearm_m", "max_speed_m_s", "stable_ticks"});
        Rule rule;
        rule.id = Name(j, "id");
        rule.source = Name(j, "source");
        rule.condition = Name(j, "when");
        rule.cue = j.value("cue", "");
        rule.anchor = j.value("anchor", "");
        Require(eventIds.insert(rule.id).second && ids.count(rule.source),
                rule.id + ": duplicate event or missing source");
        Require(rule.condition == "settled_closed" || rule.condition == "settled" ||
                    rule.condition == "drive_started" || rule.condition == "blocked" || rule.condition == "unblocked",
                "invalid event condition");
        Require(!a || rule.anchor.empty() || a->sockets.count(rule.anchor), "unknown socket " + rule.anchor);
        const bool linear =
            std::find_if(p.drivers.begin(), p.drivers.end(), [&](const Driver& d) { return d.id == rule.source; })
                ->slider;
        Require(!j.contains(linear ? "enter_deg" : "enter_m") && !j.contains(linear ? "rearm_deg" : "rearm_m") &&
                    !j.contains(linear ? "max_speed_deg_s" : "max_speed_m_s"),
                rule.id + ": wrong event unit");
        rule.enter = Number(j, linear ? "enter_m" : "enter_deg", linear ? .001f : .5f, 0, 360);
        rule.leave = Number(j, linear ? "rearm_m" : "rearm_deg", linear ? .005f : 3.f, rule.enter, 360);
        Require(rule.leave > rule.enter, rule.id + ": rearm threshold must be larger than enter threshold");
        rule.speed = Number(j, linear ? "max_speed_m_s" : "max_speed_deg_s", linear ? .01f : 2.f, .00001f);
        auto ticks = Number(j, "stable_ticks", 3, 1, 600);
        Require(ticks == std::floor(ticks), "expected integer stable_ticks");
        rule.ticks = uint32_t(ticks);
        p.rules.push_back(std::move(rule));
    }
    if (def.contains("quadruped"))
        CompileGait(p, def.at("quadruped"), a, writers);
    Require(!p.drivers.empty() || p.gait.enabled, "motion has no drivers or gait");
    if (a)
    {
        for (auto& o : a->outputs)
            if (o.proxy && o.joint)
            {
                Require(writers.count(o.joint) && !p.gait.enabled, "moving proxy needs its own independent driver");
                for (auto parent = a->rig[o.joint].parent; parent; parent = a->rig[parent].parent)
                    Require(!writers.count(parent), "nested moving collision chains are unsupported");
            }
        if (p.gait.enabled)
            Require(a->proxies.empty(), "the quadruped controller owns the only body collider");
    }
    return p;
}

void CheckControls(const Plan& plan, const Json& values)
{
    Require(values.is_object(), "expected control values");
    for (auto it = values.begin(); it != values.end(); ++it)
    {
        auto found = plan.controls.find(it.key());
        Require(found != plan.controls.end(), "unknown control: " + it.key());
        Scalar(it.value(), it.key(), found->second.lo, found->second.hi);
    }
}

bool Validate(const Json& def, const PrefabAssembly* rig, std::string& error)
try
{
    Compile(def, rig);
    return true;
}
catch (const std::exception& ex)
{
    error = ex.what();
    return false;
}

bool ValidateScene(const Scene& scene, std::string& error)
try
{
    const auto& lib = scene.Motions();
    const auto* bindings = scene.ComponentNodes("Motion");
    if (lib.is_object() && lib.empty() && (!bindings || bindings->empty()))
        return true;
    Require(lib.is_object() && lib.size() <= 1024, "invalid motions library");
    for (auto it = lib.begin(); it != lib.end(); ++it)
    {
        Require(!it.key().empty() && it.key().size() <= 128, "bad motion asset id");
        Compile(it.value(), nullptr);
    }
    std::set<std::string> live;
    for (auto* b : scene.FindComponents<Binding>(false))
    {
        Require(live.insert(b->identity).second && !b->identity.empty(), "duplicate motion identity");
        CheckControls(ForNode(*b->Owner(), lib.at(b->asset)), b->controls);
    }
    return true;
}
catch (const std::exception& ex)
{
    error = ex.what();
    return false;
}

bool Define(Scene& scene, const std::string& name, const Json& def, std::string& error)
try
{
    Require(!name.empty() && name.size() <= 128 && (scene.Motions().contains(name) || scene.Motions().size() < 1024),
            "invalid motion id or capacity");
    Compile(def, nullptr);
    for (auto* b : scene.FindComponents<Binding>(false))
        if (b->asset == name)
            CheckControls(ForNode(*b->Owner(), def), b->controls);
    scene.Motions()[name] = def;
    scene.BumpRevision("motion.define");
    return true;
}
catch (const std::exception& ex)
{
    error = ex.what();
    return false;
}

bool Bind(SceneNode& root, const std::string& name, const Json& values, std::string& error)
try
{
    auto* scene = root.OwnerScene();
    const auto& def = scene->Motions().at(name);
    CheckControls(ForNode(root, def), values);
    const auto id = Identity(root);
    for (auto* existing : scene->FindComponents<Binding>(false))
        Require(existing->Owner() == &root || existing->identity != id, "duplicate actor " + id);
    auto& b = root.AddComponent<Binding>();
    b.asset = name;
    if (b.identity.empty())
        b.identity = id;
    b.controls = values;
    scene->BumpRevision("motion.bind");
    return true;
}
catch (const std::exception& ex)
{
    error = ex.what();
    return false;
}

bool SetControls(SceneNode& root, const Json& values, std::string& error)
{
    auto* b = root.GetComponent<Binding>();
    if (!b)
    {
        error = "motion not bound";
        return false;
    }
    return b->ApplyPatch({{"controls", values}}, false, error);
}

bool Conflicts(const SceneNode& root, const Json& edit, std::string& error)
{
    if (!root.GetComponent<Binding>())
        return false;
    for (auto key : {"angles", "offsets", "instances"})
        if (edit.contains(key))
        {
            error = "Unbind Motion before directly editing its pose or distribution";
            return true;
        }
    return false;
}

const TypeDesc& Binding::StaticTypeDesc()
{
    static auto desc = TypeBuilder<Binding>("Motion", "Declarative motion binding and authored targets").Build();
    return desc;
}
std::unique_ptr<SceneComponent> Binding::Clone() const
{
    auto copy = std::make_unique<Binding>(*this);
    copy->identity.clear();
    return copy;
}
void Binding::OnAttach(SceneNode& node)
{
    SceneComponent::OnAttach(node);
    if (identity.empty())
        identity = Identity(node);
}
Json Binding::Serialize(AgentDetailLevel) const
{
    return {{"asset", asset},
            {"id", identity.empty() && Owner() ? Identity(*Owner()) : identity},
            {"controls", controls},
            {"enabled", enabled_}};
}
bool Binding::Deserialize(const Json& data, std::string& error)
try
{
    Fields(data, {"asset", "id", "controls", "enabled"});
    asset = Name(data, "asset");
    identity = data.value("id", std::string());
    if (identity.empty() && Owner())
        identity = Identity(*Owner());
    Require(identity.size() <= 256, "motion identity too long");
    controls = data.value("controls", Json::object());
    enabled_ = data.value("enabled", true);
    return true;
}
catch (const std::exception& ex)
{
    error = ex.what();
    return false;
}
bool Binding::ApplyPatch(const Json& patch, bool dryRun, std::string& error)
try
{
    Require(Owner() && OwnerScene(), "Use bind_motion to attach a Motion component");
    Fields(patch, {"controls", "enabled"});
    auto changes = patch.value("controls", Json::object());
    CheckControls(ForNode(*Owner(), OwnerScene()->Motions().at(asset)), changes);
    auto enabled = patch.value("enabled", enabled_);
    if (!dryRun)
    {
        controls.update(changes);
        enabled_ = enabled;
        MarkSceneDirty("motion.controls");
    }
    return true;
}
catch (const std::exception& ex)
{
    error = ex.what();
    return false;
}

Json Schema()
{
    static const auto schema = R"({
        "schema_version":1, "tick_hz":60, "rig":"prefab",
        "joints":["hinge","slider"],
        "responses":["linear","smooth","spring"],
        "collision":"hold_and_resume",
        "ops":["define_motion","bind_motion","set_motion_controls","unbind_motion"],
        "events":["drive_started","blocked","unblocked","settled","settled_closed","foot_down"]
    })"_schema;
    return schema.Get();
}
} // namespace Aurora::Motion
