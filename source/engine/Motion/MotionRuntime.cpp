#include "Motion/MotionDetail.h"
#include "Core/DeterministicRandom.h"
#include "Scene/ColliderComponent.h"
#include "Scene/InputState.h"
#include <algorithm>
#include <tuple>

namespace Aurora::Motion
{
Input KeyboardDrive(const InputState& keys)
{
    auto down = [&](unsigned first, unsigned second) { return float(keys.IsKeyDown(first) || keys.IsKeyDown(second)); };
    Input input;
    input.forward = down(KeyEvent::KEYCODE_W, KeyEvent::KEYCODE_UP) - down(KeyEvent::KEYCODE_S, KeyEvent::KEYCODE_DOWN);
    input.turn = down(KeyEvent::KEYCODE_A, KeyEvent::KEYCODE_LEFT) - down(KeyEvent::KEYCODE_D, KeyEvent::KEYCODE_RIGHT);
    return input;
}

Json Event::Describe() const
{
    return {{"tick", tick},   {"instance_id", instance}, {"source_path", source},
            {"event_id", id}, {"sequence", sequence},    {"position_m", V(position)},
            {"speed", speed}, {"surface_id", surface},   {"cue", cue},
            {"seed", seed}};
}

namespace
{
constexpr size_t MaxHistory = 4096;
constexpr size_t MaxInputs = 1024;

// Identify authored joint frames, anchors and collision shapes. Child IDs,
// appearance tokens and Jolt handles change on a normal scene restore.
uint64_t RigSignature(const PrefabAssembly& rig)
{
    auto frame = [](const Transform& t) -> Json
    {
        auto q = t.GetRotation();
        return {V(t.GetTranslation()), {q.w, q.x, q.y, q.z}, V(t.GetScale())};
    };
    Json geometry = Json::array({rig.joints});
    for (auto& j : rig.rig)
        geometry.push_back({j.path, j.parent, frame(j.rest)});
    for (auto& [path, s] : rig.sockets)
        geometry.push_back({path, s.joint, frame(s.offset)});
    for (auto& p : rig.proxies)
        geometry.push_back({p.owner, p.collider, frame(p.offset)});
    return HashString64(geometry.dump());
}

void Setup(Instance& actor, const Binding& binding, Scene& scene, PhysicsWorld& world)
{
    auto& root = *binding.Owner();
    auto* prefab = root.GetComponent<PrefabInstance>();
    Require(prefab && prefab->LastBuild() && prefab->LastBuild()->single, "motion requires one built prefab");
    auto rig = prefab->SharedBuild();
    const auto& def = scene.Motions().at(binding.asset);
    auto frame = Compose(rig->placement, root.WorldTransform());
    Require(Uniform(root.WorldScale()) && Uniform(rig->placement.GetScale()), "motion needs positive uniform scale");
    if (actor.rig != rig || actor.definition != def || actor.asset != binding.asset)
    {
        const auto signature = HashString64(def.dump());
        auto plan = Compile(def, rig.get());
        Require(plan.prefab == prefab->asset, "rig does not match prefab");
        CheckControls(plan, binding.controls);
        Instance next;
        next.id = binding.identity;
        next.node = root.Id();
        next.asset = binding.asset;
        next.build = prefab->BuildCount();
        next.signature = signature;
        next.definition = def;
        next.geometry = RigSignature(*rig);
        next.rig = rig;
        next.plan = std::move(plan);
        next.sequence = actor.sequence;
        next.root = frame;
        for (const auto& j : rig->rig)
            next.values.push_back(j.initial);
        next.pose.resize(rig->rig.size());
        next.latches.resize(next.plan.rules.size());
        for (const auto& d : next.plan.drivers)
        {
            DriveState s;
            s.start = s.target = s.position = next.values[d.joint];
            next.drives.push_back(s);
        }
        for (size_t n = 0; n < rig->outputs.size(); ++n)
        {
            auto& output = rig->outputs[n];
            if (!output.proxy)
                continue;
            next.ignored.push_back(output.node);
            if (!output.joint)
                continue;
            auto* proxy = scene.FindById(output.node);
            auto* c = proxy ? proxy->GetComponent<ColliderComponent>() : nullptr;
            Require(c && c->mode_ == ColliderMode::Box && !c->isTrigger_, "expected solid box proxy");
            if (c->motion_ != ColliderMotion::Kinematic || c->includeInstances_)
            {
                c->motion_ = ColliderMotion::Kinematic;
                c->includeInstances_ = false;
                c->MarkColliderDirty();
            }
            next.colliders.emplace(n, c);
        }
        // Rehydrating a scene (e.g. undo) changes generated IDs. Match by authored
        // identity and joint layout, never by the addresses of generated nodes.
        if (actor.rig && actor.signature == signature && actor.asset == binding.asset &&
            actor.geometry == next.geometry && actor.values.size() == next.values.size())
        {
            next.drives = actor.drives;
            next.latches = actor.latches;
            next.values = actor.values;
            next.gait = std::move(actor.gait);
            next.bodyPose = actor.bodyPose;
            next.root = actor.root;
        }
        actor = std::move(next);
    }
    if (actor.plan.gait.enabled)
    {
        if (!actor.gait || (actor.root.GetTranslation() - frame.GetTranslation()).LengthSQ() > 1.e-10f ||
            (actor.root.ForwardDir() - frame.ForwardDir()).LengthSQ() > 1.e-10f)
        {
            actor.gait = std::make_unique<Gait>();
            actor.bodyPose = Transform{};
        }
    }
    actor.root = frame;
    for (const auto& [key, c] : actor.plan.controls)
        actor.controls[key] = binding.controls.value(key, c.initial);
    actor.Evaluate();
    actor.Publish(scene, world);
}

void CheckRequest(const Instance& i, const Input& input, uint64_t current)
{
    Require(input.tick > current && input.tick - current <= 36000, "input tick must be in the next 36000 steps");
    Require(input.duration >= 1 && input.duration <= 3600, "duration must be 1..3600 ticks");
    Require(std::abs(input.forward) <= 1 && std::abs(input.turn) <= 1, "axes must be finite in [-1,1]");
    Require(i.gait || (input.forward == 0 && input.turn == 0), "axes require a locomotion controller");
    CheckControls(i.plan, input.controls);
}
} // namespace

struct Runtime::Impl
{
    Scene& scene;
    PhysicsWorld& physics;
    uint64_t seed, tick = 0, epoch = 1, cursor = 0;
    double remainder = 0, dropped = 0;
    std::map<std::string, Instance> live;
    std::vector<Input> inputs;
    std::deque<Event> log;
    Impl(Scene& s, PhysicsWorld& w, uint64_t value) : scene(s), physics(w), seed(value) {}

    void Step(const Hooks& hooks)
    {
        ++tick;
        std::vector<Capsule> actors;
        if (hooks.collectActors)
            hooks.collectActors(tick, actors);
        for (auto& [id, i] : live)
        {
            i.input = Input{};
            for (const auto& request : inputs)
                if (request.instance == id && request.tick <= tick && tick - request.tick < request.duration)
                    i.input = request;
            if (i.input.instance.empty() && hooks.manualInput)
            {
                hooks.manualInput(id, i.input);
                CheckControls(i.plan, i.input.controls);
                Require(std::abs(i.input.forward) <= 1 && std::abs(i.input.turn) <= 1, "bad manual input");
            }
            if (i.gait)
            {
                const auto& cfg = i.plan.gait;
                actors.push_back({i.node, i.gait->position, cfg.radius, cfg.height});
            }
        }
        inputs.erase(std::remove_if(inputs.begin(), inputs.end(),
                                    [&](const Input& q) { return q.tick <= tick && tick - q.tick + 1 >= q.duration; }),
                     inputs.end());

        std::vector<Event> pending;
        auto sink = [&](Instance& i) -> Emitter
        {
            return [&, this](Event e)
            {
                e.instance = i.id;
                e.tick = tick;
                e.sequence = ++i.sequence;
                auto salt = HashSeed64(HashString64(e.instance), HashString64(e.source));
                e.seed = HashSeed64(HashSeed64(seed, salt), HashSeed64(HashString64(e.id), e.sequence));
                pending.emplace_back(std::move(e));
            };
        };
        for (auto& [id, i] : live)
        {
            StepDrivers(i, physics, actors, sink(i));
            for (auto& drive : i.drives)
                if (drive.blocked)
                    if (auto* blocker = scene.FindById(drive.obstruction);
                        blocker && blocker->IsPrefabDerived() && blocker->Parent())
                        drive.obstruction = blocker->Parent()->Id();
            if (!i.gait)
                i.Publish(scene, physics);
        }
        for (auto& [id, i] : live)
            if (i.gait)
            {
                StepGait(i, scene, physics, actors, sink(i));
                i.Publish(scene, physics);
                for (auto& a : actors)
                    if (a.node == i.node)
                        a.base = i.gait->position;
            }
        if (hooks.updateActors)
            hooks.updateActors(tick, float(StepSeconds), actors);
        // Resolve sound locations once in the final world frame, even when
        // the driver list refers to a child before its parent.
        if (hooks.servo)
            for (auto& [id, i] : live)
            {
                for (size_t n = 0; n < i.drives.size(); ++n)
                {
                    auto& d = i.plan.drivers[n];
                    auto position = Compose(i.pose[d.joint], i.root).GetTranslation();
                    hooks.servo(id + "/" + d.path, position, std::abs(i.drives[n].velocity) / d.speed, i.node);
                }
            }
        std::stable_sort(
            pending.begin(), pending.end(), [](const Event& a, const Event& b)
            { return std::tie(a.instance, a.source, a.sequence) < std::tie(b.instance, b.source, b.sequence); });
        for (auto& e : pending)
        {
            if (!e.anchor.empty())
            {
                auto& actor = live.at(e.instance);
                e.position =
                    actor.rig->sockets.count(e.anchor)
                        ? actor.Socket(e.anchor).GetTranslation()
                        : Compose(actor.pose[actor.rig->jointIndices.at(e.anchor)], actor.root).GetTranslation();
            }
            ++cursor;
            log.emplace_back(std::move(e));
            if (log.size() > MaxHistory)
                log.pop_front();
            if (hooks.onEvent)
                hooks.onEvent(log.back());
        }
        if (hooks.afterTick)
            hooks.afterTick(tick);
    }
};

Runtime::Runtime(Scene& s, PhysicsWorld& w, uint64_t seed) : impl_(std::make_unique<Impl>(s, w, seed)) {}
Runtime::~Runtime() = default;
uint64_t Runtime::Tick() const { return impl_->tick; }
uint64_t Runtime::Epoch() const { return impl_->epoch; }
bool Runtime::HasInput(const std::string& instance, uint64_t when) const
{
    for (auto& q : impl_->inputs)
        if (q.instance == instance && q.tick <= when && when - q.tick < q.duration)
            return true;
    return false;
}

bool Runtime::Sync(std::string& error)
try
{
    auto& r = *impl_;
    std::set<std::string> seen;
    if (auto* ids = r.scene.ComponentNodes("Motion"))
        for (auto node : *ids)
        {
            auto* owner = r.scene.FindById(node);
            if (!owner || !owner->IsActiveInHierarchy())
                continue;
            auto* b = owner->GetComponent<Binding>();
            if (!b || !b->IsEnabled())
                continue;
            Require(!b->identity.empty() && seen.insert(b->identity).second, "missing or duplicate motion identity");
            auto& i = r.live[b->identity];
            Setup(i, *b, r.scene, r.physics);
        }
    for (auto it = r.live.begin(); it != r.live.end();)
    {
        auto& i = it->second;
        if (seen.count(it->first))
        {
            ++it;
            continue;
        }
        if (hooks.servo)
            for (auto& d : i.plan.drivers)
                hooks.servo(i.id + "/" + d.path, Vector3f::ZERO, 0, i.node);
        Release(it->first);
        if (auto* node = r.scene.FindById(i.node))
        {
            auto* prefab = node->GetComponent<PrefabInstance>();
            if (prefab && prefab->LastBuild() == i.rig.get() && !prefab->Rebuild(error))
                return false;
        }
        it = r.live.erase(it);
    }
    if (!r.physics.SyncFromScene(r.scene, {}, &error))
        return false;
    for (auto& [id, i] : r.live)
        if (i.gait && !i.gait->ready)
        {
            if (!InitGait(i, r.scene, r.physics, error))
                return false;
            i.Publish(r.scene, r.physics);
        }
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

bool Runtime::Advance(double seconds, bool explicitStep, std::string& error)
try
{
    Require(std::isfinite(seconds) && seconds >= 0 && seconds <= 60, "invalid motion time");
    if (!Sync(error))
        return false;
    auto& r = *impl_;
    r.remainder += seconds;
    // dt supplied by the host is often float; tolerate a few ulps at the tick boundary.
    auto count = uint32_t(std::floor((r.remainder + 1.e-9) / StepSeconds));
    r.remainder = std::max(0., r.remainder - StepSeconds * count);
    if (!explicitStep && count > 8)
    {
        r.dropped += (count - 8) * StepSeconds;
        count = 8;
    }
    for (uint32_t k = 0; k < count; ++k)
        r.Step(hooks);
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

bool Runtime::Submit(Input input, std::string& error)
try
{
    auto& r = *impl_;
    auto it = r.live.find(input.instance);
    Require(it != r.live.end(), "unknown instance: " + input.instance);
    Require(r.inputs.size() < MaxInputs, "motion input queue full");
    if (!input.tick)
        input.tick = r.tick + 1;
    CheckRequest(it->second, input, r.tick);
    r.inputs.emplace_back(std::move(input));
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

void Runtime::Release(const std::string& instance)
{
    auto& requests = impl_->inputs;
    requests.erase(
        std::remove_if(requests.begin(), requests.end(), [&](const Input& q) { return q.instance == instance; }),
        requests.end());
}

bool Runtime::Anchor(const std::string& id, const std::string& path, Transform& out) const
{
    auto it = impl_->live.find(id);
    if (it == impl_->live.end() || !it->second.rig)
        return false;
    auto& i = it->second;
    if (path.empty())
        out = Compose(i.bodyPose, i.root);
    else if (i.rig->sockets.count(path))
        out = i.Socket(path);
    else if (i.rig->jointIndices.count(path))
        out = Compose(i.pose[i.rig->jointIndices.at(path)], i.root);
    else
        return false;
    return true;
}

Json Runtime::Status() const
{
    const auto& r = *impl_;
    auto instances = Json::array();
    for (auto& [id, i] : r.live)
        instances.push_back({{"instance_id", id}, {"asset", i.asset}, {"node", i.node}});
    return {{"tick", r.tick},
            {"hz", 60},
            {"remainder_s", r.remainder},
            {"dropped_s", r.dropped},
            {"queued", r.inputs.size()},
            {"epoch", r.epoch},
            {"cursor", r.cursor},
            {"instances", instances}};
}

Json Runtime::Inspect(const std::string& id, bool full) const
{
    auto it = impl_->live.find(id);
    if (it == impl_->live.end() || !it->second.rig)
        return nullptr;
    const auto& i = it->second;
    Json result = {{"instance_id", id},        {"asset", i.asset},
                   {"node", i.node},           {"tick", Tick()},
                   {"controls", i.controls},   {"input_owner", HasInput(id, Tick() + 1) ? "agent" : "host"},
                   {"sequence", i.sequence},   {"build", i.build},
                   {"drivers", Json::object()}};
    for (size_t n = 0; n < i.drives.size(); ++n)
    {
        const auto& d = i.plan.drivers[n];
        const auto& s = i.drives[n];
        auto& info = result["drivers"][d.id];
        info = {{"unit", d.slider ? "m" : "deg"},
                {"position", s.position},
                {"velocity", s.velocity},
                {"target", s.target},
                {"blocked", s.blocked},
                {"obstruction", s.obstruction},
                {"queries", s.queries}};
        for (auto index : d.proxies)
        {
            auto proxy = i.rig->outputs[index].node;
            info["proxies"].push_back({{"node", proxy}, {"body_id", impl_->physics.KinematicBodyId(proxy)}});
        }
    }
    if (i.gait)
    {
        result["gait"] = GaitState(i);
        if (!full)
            result["gait"].erase("feet");
    }
    if (full)
    {
        for (auto& [path, s] : i.rig->sockets)
            result["anchors"][path] = V(i.Socket(path).GetTranslation());
        for (auto& [path, k] : i.rig->jointIndices)
            result["joints"][path] = i.values[k];
    }
    result["truncated"] = !full;
    result["omitted"] = full ? 0 : i.rig->sockets.size() + i.rig->jointIndices.size() + (i.gait ? 4 : 0);
    return result;
}

Json Runtime::Events(uint64_t epoch, uint64_t cursor, size_t limit, const std::string& instance) const
{
    auto& r = *impl_;
    const auto first = r.cursor - r.log.size();
    const bool gap = (epoch && epoch != r.epoch) || cursor < first || cursor > r.cursor;
    if (gap)
        cursor = first;
    limit = std::clamp<size_t>(limit, 1, 256);
    auto out = Json::array();
    while (cursor < r.cursor && out.size() < limit)
    {
        auto& e = r.log[size_t(cursor++ - first)];
        if (instance.empty() || instance == e.instance)
            out.push_back(e.Describe());
    }
    return {{"epoch", r.epoch},
            {"cursor", cursor},
            {"gap", gap},
            {"truncated", cursor < r.cursor},
            {"omitted", r.cursor - cursor},
            {"events", out}};
}

Json Runtime::Capture() const
{
    const auto& r = *impl_;
    auto actors = Json::object();
    for (const auto& [id, i] : r.live)
    {
        auto drives = Json::array(), latches = Json::array();
        for (auto& s : i.drives)
            drives.push_back(
                {s.position, s.velocity, s.start, s.target, s.elapsed, s.started, s.blocked, s.obstruction, s.queries});
        for (auto& l : i.latches)
            latches.push_back({l.armed, l.stable});
        auto& a = actors[id];
        a = {{"signature", i.signature}, {"geometry", i.geometry}, {"sequence", i.sequence},
             {"values", i.values},       {"drives", drives},       {"latches", latches}};
        if (i.gait)
            a["gait"] = GaitState(i);
    }
    auto inputs = Json::array();
    for (auto& q : r.inputs)
        inputs.push_back({q.instance, q.tick, q.duration, q.forward, q.turn, q.controls});
    return {{"version", 1},         {"seed", r.seed},   {"tick", r.tick},  {"remainder", r.remainder},
            {"dropped", r.dropped}, {"actors", actors}, {"inputs", inputs}};
}

bool Runtime::Restore(const Json& state, std::string& error)
try
{
    if (!Sync(error))
        return false;
    auto& r = *impl_;
    const auto& actors = state.at("actors");
    Require(state.at("version") == 1 && actors.size() == r.live.size(), "incompatible motion checkpoint");
    const auto tick = state.at("tick").get<uint64_t>();
    std::vector<Input> pending;
    for (auto& q : state.at("inputs"))
    {
        Input request{q.at(0).get<std::string>(), q.at(1), q.at(2), q.at(3), q.at(4), q.at(5)};
        Require(request.tick && request.tick + request.duration > tick && pending.size() < MaxInputs,
                "bad saved input");
        CheckRequest(r.live.at(request.instance), request, std::min(tick, request.tick - 1));
        pending.emplace_back(std::move(request));
    }
    for (auto& [id, i] : r.live)
    {
        auto& a = actors.at(id);
        Require(i.signature == a.at("signature").get<uint64_t>() && i.geometry == a.at("geometry").get<uint64_t>() &&
                    a.at("values").size() == i.values.size() && a.at("drives").size() == i.drives.size() &&
                    a.at("latches").size() == i.latches.size() && a.contains("gait") == bool(i.gait),
                "changed motion or rig: " + id);
    }
    for (auto& [id, i] : r.live)
    {
        auto& a = actors.at(id);
        i.sequence = a.at("sequence");
        i.values = a.at("values").get<std::vector<float>>();
        for (size_t n = 0; n < i.drives.size(); ++n)
        {
            const auto& d = a.at("drives").at(n);
            i.drives[n] = {d.at(0), d.at(1), d.at(2), d.at(3), d.at(4), d.at(5), d.at(6), d.at(7), d.at(8)};
        }
        for (size_t n = 0; n < i.latches.size(); ++n)
        {
            const auto& l = a.at("latches").at(n);
            i.latches[n] = {l.at(0), l.at(1)};
        }
        if (!i.gait)
        {
            i.Evaluate();
            i.Publish(r.scene, r.physics);
        }
    }
    // Refresh virtual character contacts against the restored doors, never the future pose.
    for (auto& [id, i] : r.live)
        if (i.gait)
        {
            LoadGait(i, actors.at(id).at("gait"));
            i.Publish(r.scene, r.physics);
        }
    r.seed = state.at("seed");
    r.tick = tick;
    r.remainder = state.at("remainder");
    r.dropped = state.at("dropped");
    r.inputs = std::move(pending);
    ++r.epoch;
    r.log.clear();
    r.cursor = 0;
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}

CheckpointProvider Runtime::Checkpoint()
{
    return {[this]() { return Capture(); }, [this](const Json& data, std::string& err) { return Restore(data, err); },
            CheckpointProvider::Phase::Dependent};
}

bool Runtime::Preview(const std::string& id, const Json& values, uint32_t steps, Json& out, std::string& error) const
try
{
    const auto& i = impl_->live.at(id);
    CheckControls(i.plan, values);
    Require(steps <= 3600, "preview exceeds 3600 ticks");
    out = {{"steps", steps}, {"collision_checked", false}, {"drivers", Json::object()}};
    for (size_t n = 0; n < i.drives.size(); ++n)
    {
        auto s = i.drives[n];
        const auto& d = i.plan.drivers[n];
        const auto& joint = i.rig->rig[d.joint];
        for (uint32_t k = 0; k < steps; ++k)
        {
            Integrate(d, s, i.plan.controls.at(d.input), values.value(d.input, i.controls.at(d.input)));
            auto value = std::clamp(s.position, joint.minimum, joint.maximum);
            if (value != s.position)
                s.velocity = 0;
            s.position = value;
            s.blocked = false;
        }
        out["drivers"][d.id] = s.position;
    }
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    return false;
}
} // namespace Aurora::Motion
