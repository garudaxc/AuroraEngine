#include "Motion/MotionDetail.h"
#include "Motion/MotionPose.h"
#include <algorithm>

namespace Aurora::Motion
{
void CompileGait(Plan& plan, const Json& def, const PrefabAssembly* a, std::set<size_t>& writers)
{
    Fields(def, {"radius_m", "height_m", "speed_m_s", "yaw_deg_s", "step_m", "lift_m", "slope_deg", "period_s", "reach",
                 "legs"});
    auto& g = plan.gait;
    g.enabled = true;
    g.radius = Number(def, "radius_m", g.radius, .08f, 2);
    g.height = Number(def, "height_m", g.height, 2 * g.radius + .04f, 6);
    g.maxSpeed = Number(def, "speed_m_s", g.maxSpeed, .01f, 3);
    g.turnRate = Number(def, "yaw_deg_s", g.turnRate * Deg, 1, 180) * Rad;
    g.maxStep = Number(def, "step_m", g.maxStep, .01f, 1);
    g.lift = Number(def, "lift_m", g.lift, .01f, 1);
    g.maxSlope = Number(def, "slope_deg", g.maxSlope, 5, 60);
    g.period = Number(def, "period_s", g.period, .4f, 3);
    g.reach = Number(def, "reach", g.reach, .5f, 1);
    Require(g.height >= 2 * g.radius + .04f, "quadruped capsule too short");
    auto& legs = def.at("legs");
    Require(legs.is_array() && legs.size() == 4, "provide four legs in footfall order");
    std::set<std::string> names;
    for (auto& spec : legs)
    {
        Fields(spec, {"name", "tip", "bend", "rest_m", "hip", "thigh", "knee", "pad"});
        Leg l{};
        l.name = spec.at("name").get<std::string>();
        l.tip = spec.at("tip").get<std::string>();
        l.bend = Number(spec, "bend", 1, -1, 1);
        l.rest = Vec(spec.at("rest_m"));
        Require(!l.name.empty() && !l.tip.empty() && names.insert(l.name).second && std::abs(l.bend) == 1 &&
                    std::abs(l.rest.z) < 1.e-4f,
                "bad leg name, bend or rest point");
        auto joint = [&](const char* key, size_t parent, Vector3f axis) -> size_t
        {
            auto path = spec.at(key).get<std::string>();
            Require(!path.empty(), l.name + ": missing " + key);
            if (!a)
                return 0;
            auto index = a->jointIndices.at(path);
            auto& j = a->rig[index];
            Require(index && !j.slider && j.parent == parent && j.axis.Dot(axis) > .99999f &&
                        std::abs(j.rest.GetRotation().w) > .99999f && writers.insert(index).second,
                    path + ": invalid leg hierarchy, axis, rest frame or duplicate writer");
            return index;
        };
        l.hip = joint("hip", 0, Vector3f::UNIT_Y);
        l.thigh = joint("thigh", l.hip, Vector3f::UNIT_X);
        l.knee = joint("knee", l.thigh, Vector3f::UNIT_X);
        l.pad = joint("pad", l.knee, Vector3f::UNIT_X);
        if (a)
        {
            const auto& socket = a->sockets.at(l.tip);
            auto upper = a->rig[l.knee].rest.GetTranslation(), lower = a->rig[l.pad].rest.GetTranslation();
            l.upper = -upper.z;
            l.lower = -lower.z;
            Require(socket.joint == l.pad && socket.offset.GetTranslation().LengthSQ() < 1.e-9f &&
                        a->rig[l.thigh].rest.GetTranslation().LengthSQ() < 1.e-9f && l.upper > .01f && l.lower > .01f &&
                        std::abs(upper.x) + std::abs(upper.y) + std::abs(lower.x) + std::abs(lower.y) < .0001f,
                    "leg segments must extend along -Z to the sole pivot");
            Require((l.rest - a->rig[l.hip].rest.GetTranslation()).Length() < (l.upper + l.lower) * g.reach,
                    l.name + ": rest point out of reach");
        }
        g.legs.push_back(l);
    }
}

namespace
{
constexpr float dt = float(StepSeconds);
constexpr float TwoPi = 6.283185307f;
Vector3f Turn(float yaw, const Vector3f& offset) { return Quaternionf(Vector3f::UNIT_Z, yaw).Transform(offset); }
Vector3f Rest(const Instance& i, int n, float lead = 0)
{
    auto& g = *i.gait;
    auto future = g.position + Turn(g.yaw + g.yawRate * lead * .5f, Vector3f::UNIT_Y) * (g.velocity * lead);
    return future + Turn(g.yaw + g.yawRate * lead, i.plan.gait.legs[n].rest);
}

bool Probe(Instance& i, PhysicsWorld& world, Vector3f point, PhysicsHit& hit)
{
    auto& cfg = i.plan.gait;
    ++i.gait->queries;
    const float span = cfg.maxStep + .21f;
    if (!world.Raycast(point + Vector3f::UNIT_Z * span, -Vector3f::UNIT_Z, 2 * span,
                       kPhysicsMaskStatic | kPhysicsMaskTerrain, hit, InvalidNodeId, true))
        return false;
    return hit.normal.z >= std::cos(cfg.maxSlope * Rad) && std::abs(point.z - hit.point.z) <= cfg.maxStep + .035f;
}

void BodyFrame(Instance& i)
{
    auto& g = *i.gait;
    Transform visual;
    visual.SetTranslation(g.position + Vector3f::UNIT_Z * g.height);
    visual.SetRotation(Product(FromTo(Vector3f::UNIT_Z, g.normal), Quaternionf(Vector3f::UNIT_Z, g.yaw)));
    i.bodyPose = Compose(visual, i.root.Inverse());
}

void UpdateBody(Instance& i)
{
    auto& g = *i.gait;
    Vector3f mean = Vector3f::ZERO;
    int supports = 0;
    for (auto& f : g.feet)
        if (f.mode == Foot::Support)
        {
            mean += f.lock;
            ++supports;
        }
    if (supports >= 3)
    {
        mean = mean / float(supports);
        float xx = 0, xy = 0, yy = 0, xz = 0, yz = 0;
        for (auto& f : g.feet)
            if (f.mode == Foot::Support)
            {
                auto d = f.lock - mean;
                xx += d.x * d.x;
                xy += d.x * d.y;
                yy += d.y * d.y;
                xz += d.x * d.z;
                yz += d.y * d.z;
            }
        const float det = xx * yy - xy * xy;
        if (det > 1.e-6f)
        {
            auto normal = Unit({xy * yz - yy * xz, xy * xz - xx * yz, det}, Vector3f::UNIT_Z);
            if (normal.z > .7f)
                g.normal = Unit(g.normal * .84f + normal * .16f, Vector3f::UNIT_Z);
            float z = (mean - g.position).Dot(g.normal) / std::max(.7f, g.normal.z);
            g.height += .18f * (std::clamp(z, -.18f, .18f) - g.height);
        }
    }
    BodyFrame(i);
}

void SolveLegs(Instance& i, bool measure)
{
    auto& g = *i.gait;
    const auto body = Compose(i.bodyPose, i.root);
    const auto inv = body.Inverse();
    for (int n = 0; n < 4; ++n)
    {
        auto& leg = i.plan.gait.legs[n];
        auto& foot = g.feet[n];
        auto joint = [&](size_t j, float radians)
        {
            const auto& spec = i.rig->rig[j];
            i.values[j] = std::clamp(radians * Deg, spec.minimum, spec.maximum);
            return i.values[j] * Rad;
        };
        auto goal = inv.TransformPoint(foot.previous) - i.rig->rig[leg.hip].rest.GetTranslation();
        const float roll = joint(leg.hip, std::atan2(-goal.x, -goal.z));
        const auto lateral = Quaternionf(Vector3f::UNIT_Y, -roll);
        auto flat = lateral.Transform(goal);
        flat.x = 0;
        // The pole is perpendicular to the target in the sagittal plane.
        Reach reach;
        const auto pole = Vector3f(0, -flat.z, flat.y) * leg.bend;
        TwoBone(Vector3f::ZERO, flat, pole, leg.upper, leg.lower, Vector3f::UNIT_Y * leg.bend, reach);
        auto lower = reach.end - reach.middle;
        const float top = joint(leg.thigh, std::atan2(reach.middle.y, -reach.middle.z));
        const float knee = joint(leg.knee, std::remainder(std::atan2(lower.y, -lower.z) - top, TwoPi));
        auto up = lateral.Transform(inv.TransformDirection(foot.normal));
        joint(leg.pad, std::atan2(-up.y, up.z) - top - knee);
    }
    i.Evaluate();
    if (!measure)
        return;
    for (int n = 0; n < 4; ++n)
    {
        auto& f = g.feet[n];
        auto end = i.Socket(i.plan.gait.legs[n].tip).GetTranslation();
        f.residual = (end - f.previous).Length();
        if (f.mode == Foot::Support)
        {
            auto d = end - f.lock;
            f.maxSlip = std::max(f.maxSlip, std::hypot(d.x, d.y));
            f.penetration = std::max(f.penetration, -d.Dot(f.normal));
        }
    }
}

float Approach(float value, float target, float step) { return value + std::clamp(target - value, -step, step); }

bool Permitted(Instance& i, PhysicsWorld& world, const std::vector<Capsule>& actors, float speed, float yaw)
{
    auto& cfg = i.plan.gait;
    auto& g = *i.gait;
    const auto forward = Turn(yaw, Vector3f::UNIT_Y);
    const auto proposed = g.position + forward * (speed * dt);
    // Predict from the same pitched body frame as the leg solver. Using the
    // upright capsule here incorrectly shortens the rear legs' reach uphill.
    const auto tilt = FromTo(Vector3f::UNIT_Z, g.normal);
    const auto orient = Product(tilt, Quaternionf(Vector3f::UNIT_Z, yaw));
    const auto previous = Product(tilt, Quaternionf(Vector3f::UNIT_Z, g.yaw));
    for (auto& actor : actors)
        if (actor.node != i.node)
        {
            if (proposed.z >= actor.base.z + actor.height || proposed.z + cfg.height <= actor.base.z)
                continue;
            const float d = std::hypot(proposed.x - actor.base.x, proposed.y - actor.base.y);
            if (d < cfg.radius + actor.radius + .02f &&
                d < std::hypot(g.position.x - actor.base.x, g.position.y - actor.base.y))
            {
                g.reason = "actor";
                return false;
            }
        }
    PhysicsHit h;
    const auto braking = speed * std::abs(speed) / 6.f;
    if (std::abs(speed) > .0001f &&
        !Probe(i, world, proposed + forward * (braking + std::copysign(cfg.radius + .04f, speed)), h))
    {
        g.reason = "no_ground";
        return false;
    }
    for (int k = 0; k < 4; ++k)
    {
        const auto& foot = g.feet[k];
        auto& leg = cfg.legs[k];
        auto rest = proposed + Turn(yaw, leg.rest);
        auto offset = rest - Rest(i, k);
        const bool approaching = offset.Dot(rest - proposed) > 0;
        if (approaching && !Probe(i, world, rest + forward * braking, h))
        {
            g.reason = "foot_gap";
            return false;
        }
        if (foot.mode != Foot::Support)
            continue;
        auto local = i.rig->rig[leg.hip].rest.GetTranslation();
        auto hip = proposed + Vector3f::UNIT_Z * g.height + orient.Transform(local);
        auto shift = proposed - g.position + orient.Transform(local) - previous.Transform(local);
        auto length = (foot.lock - hip).Length();
        if (length > (leg.upper + leg.lower) * cfg.reach && (hip - foot.lock).Dot(shift) > 0)
        {
            g.reason = "reach";
            return false;
        }
    }
    return true;
}

bool Lift(Instance& i, PhysicsWorld& world, int n, float lead)
{
    auto& g = *i.gait;
    auto& foot = g.feet[n];
    for (float scale : {1.f, .5f, 0.f})
    {
        PhysicsHit h;
        if (!Probe(i, world, Rest(i, n, lead * scale), h))
            continue;
        if ((h.point - foot.lock).LengthSQ() < .0004f)
            return false;
        foot.mode = Foot::Swing;
        foot.from = foot.lock;
        foot.goal = h.point;
        foot.phase = 0;
        foot.stable = 0;
        foot.impact = 0;
        foot.normal = h.normal;
        return true;
    }
    g.reason = "invalid_landing";
    return false;
}

void AdvanceFoot(Instance& i, int n, Scene& scene, PhysicsWorld& world, const Emitter& emit)
{
    auto& g = *i.gait;
    auto& cfg = i.plan.gait;
    auto& f = g.feet[n];
    if (f.mode == Foot::Support)
        return;
    if (f.mode == Foot::Swing)
    {
        f.phase = std::min(1.f, f.phase + dt / (.2f * cfg.period));
        const float t = f.phase;
        auto point =
            f.from + (f.goal - f.from) * (t * t * (3 - 2 * t)) + Vector3f::UNIT_Z * (4 * cfg.lift * t * (1 - t));
        f.impact = std::max(0.f, (f.previous - point).Dot(f.normal) / dt);
        f.previous = point;
        if (t < 1)
            return;
        f.mode = Foot::Landing;
    }
    PhysicsHit h;
    if (!Probe(i, world, f.goal, h))
    {
        f.mode = Foot::Recover;
        f.goal = Rest(i, n);
        f.stable = 0;
        g.reason = "lost_support";
        return;
    }
    const bool recover = f.mode == Foot::Recover;
    if ((f.previous - h.point).Length() > .015f)
    {
        f.from = f.previous;
        f.goal = h.point;
        f.mode = Foot::Swing;
        f.phase = 0;
        f.stable = 0;
        return;
    }
    if (++f.stable < 2)
        return;
    f.mode = Foot::Support;
    f.previous = f.lock = h.point;
    f.normal = h.normal;
    f.surface = world.SurfaceAt(scene, h);
    if (recover)
        return;
    ++f.contacts;
    Event e;
    e.node = i.node;
    e.id = "foot_down";
    e.source = cfg.legs[n].name;
    e.position = h.point;
    e.speed = f.impact;
    e.surface = f.surface;
    e.cue = "footstep";
    emit(e);
}
} // namespace

bool InitGait(Instance& i, Scene& scene, PhysicsWorld& world, std::string& error)
{
    auto& g = *i.gait;
    const auto& cfg = i.plan.gait;
    if (std::abs(i.root.GetScale().x - 1) > .0001f || i.root.UpDir().z < .9999f)
    {
        error = "quadruped spawn must have unit scale and Z up";
        return false;
    }
    CharacterPhysicsConfig c;
    c.capsuleRadius = cfg.radius;
    c.capsuleHeight = cfg.height;
    c.maxSlopeDeg = cfg.maxSlope;
    c.maxStepHeight = c.stickToFloorStepDown = cfg.maxStep;
    auto front = i.root.ForwardDir();
    g.yaw = std::atan2(-front.x, front.y);
    PhysicsHit ground;
    if (!Probe(i, world, i.root.GetTranslation(), ground) || !g.body.Initialize(world, c, ground.point))
    {
        error = "cannot ground the quadruped controller at its spawn";
        return false;
    }
    g.position = ground.point;
    for (int k = 0; k < 4; ++k)
    {
        PhysicsHit h;
        auto& f = g.feet[k];
        if (!Probe(i, world, Rest(i, k), h))
        {
            error = "no support at spawn: " + cfg.legs[k].name;
            return false;
        }
        f.lock = f.goal = f.from = f.previous = h.point;
        f.normal = h.normal;
        f.surface = world.SurfaceAt(scene, h);
    }
    UpdateBody(i);
    SolveLegs(i, true);
    g.ready = true;
    return true;
}

void StepGait(Instance& i, Scene& scene, PhysicsWorld& world, const std::vector<Capsule>& actors, const Emitter& emit)
{
    auto& g = *i.gait;
    const auto& cfg = i.plan.gait;
    g.queries = 0;
    g.reason.clear();
    // A slope projects linear velocity onto its tangent. Do not feed this loss back into acceleration.
    float speed = Approach(g.command, i.input.forward * cfg.maxSpeed, dt * 3);
    g.yawRate = Approach(g.yawRate, i.input.turn * cfg.turnRate, dt * 6);
    for (int n = 0; n < 4; ++n)
    {
        auto& f = g.feet[n];
        if (f.mode == Foot::Support)
        {
            PhysicsHit hit;
            if (!Probe(i, world, f.lock, hit) || (hit.point - f.lock).Length() > .02f)
            {
                f.mode = Foot::Recover;
                f.goal = Rest(i, n);
                f.stable = 0;
            }
        }
        if (f.mode == Foot::Recover)
        {
            g.reason = "lost_support";
            speed = g.yawRate = 0;
        }
    }
    float yaw = std::remainder(g.yaw + g.yawRate * dt, TwoPi);
    if (!Permitted(i, world, actors, speed, yaw))
    {
        if (std::abs(g.yawRate) > 0 && !Permitted(i, world, actors, 0, yaw))
        {
            yaw = g.yaw;
            g.yawRate = 0;
        }
        speed = 0;
    }
    g.command = speed;
    g.yaw = yaw;
    auto direction = Turn(yaw, Vector3f::UNIT_Y);
    auto desired = direction * speed;
    desired.z = g.body.State().grounded ? 0.f : g.body.Config().gravity * dt;
    const auto before = g.position;
    g.body.Step(dt, desired, true, std::abs(speed) > .001f);
    g.position = g.body.State().position;
    PhysicsHit ground;
    if (!Probe(i, world, g.position, ground) || std::abs(g.position.z - before.z) > cfg.maxStep + .04f)
    {
        g.body.SetState(before, Vector3f::ZERO);
        g.position = before;
        g.reason = "unsupported";
    }
    g.velocity = (g.position - before).Dot(direction) / dt;
    if (std::abs(g.velocity) < .001f)
    {
        if (std::abs(speed) > .01f && g.reason.empty())
            g.reason = "obstacle";
        g.velocity = 0;
    }
    bool moving = std::abs(g.velocity) > .001f || std::abs(g.yawRate) > .001f;
    bool busy = false;
    for (int k = 0; k < 4; ++k)
    {
        AdvanceFoot(i, k, scene, world, emit);
        busy |= g.feet[k].mode != Foot::Support;
    }
    if (moving || busy)
        g.phase = std::min(1.f, g.phase + dt * 4 / cfg.period);
    if (!busy && (g.stopped || g.phase >= 1 || !moving))
    {
        for (int k = 0; k < 4; ++k)
        {
            int n = (g.next + k) % 4;
            const auto delta = Rest(i, n) - g.feet[n].lock;
            if (!moving && std::hypot(delta.x, delta.y) < .04f)
                continue;
            if (!Lift(i, world, n, moving ? cfg.period * .48f : 0))
                continue;
            busy = true;
            g.next = (n + 1) % 4;
            g.phase = 0;
            break;
        }
    }
    g.stopped = !busy && !moving;
    UpdateBody(i);
    SolveLegs(i, true);
}

Json GaitState(const Instance& i)
{
    auto& g = *i.gait;
    auto feet = Json::array();
    uint32_t supports = 0;
    for (const auto& f : g.feet)
    {
        feet.push_back({{"mode", int(f.mode)},
                        {"lock", V(f.lock)},
                        {"from", V(f.from)},
                        {"goal", V(f.goal)},
                        {"normal", V(f.normal)},
                        {"point", V(f.previous)},
                        {"phase", f.phase},
                        {"impact", f.impact},
                        {"slip_m", f.maxSlip},
                        {"penetration_m", f.penetration},
                        {"residual_m", f.residual},
                        {"stable", f.stable},
                        {"contacts", f.contacts},
                        {"surface_id", f.surface}});
        if (f.mode == Foot::Support)
            ++supports;
    }
    return {{"position", V(g.position)},
            {"body_velocity", V(g.body.State().velocity)},
            {"normal", V(g.normal)},
            {"yaw_deg", g.yaw * Deg},
            {"yaw", g.yaw},
            {"height", g.height},
            {"phase", g.phase},
            {"velocity", g.velocity},
            {"command", g.command},
            {"yaw_rate", g.yawRate},
            {"next", g.next},
            {"stopped", g.stopped},
            {"reason", g.reason},
            {"queries", g.queries},
            {"grounded", g.body.State().grounded},
            {"support", supports},
            {"feet", feet}};
}

void LoadGait(Instance& i, const Json& data)
{
    auto& g = *i.gait;
    g.position = Vec(data.at("position"));
    g.normal = Vec(data.at("normal"));
    g.yaw = data.at("yaw");
    g.height = data.at("height");
    g.phase = data.at("phase");
    g.velocity = data.at("velocity");
    g.command = data.at("command");
    g.yawRate = data.at("yaw_rate");
    g.next = data.at("next");
    g.stopped = data.at("stopped");
    g.queries = data.at("queries");
    g.reason = data.at("reason").get<std::string>();
    Require(g.next >= 0 && g.next < 4, "invalid foot sequence");
    for (size_t k = 0; k < 4; ++k)
    {
        const auto& j = data.at("feet").at(k);
        auto& f = g.feet[k];
        f.mode = Foot::Mode(j.at("mode").get<int>());
        f.lock = Vec(j.at("lock"));
        f.from = Vec(j.at("from"));
        f.goal = Vec(j.at("goal"));
        f.normal = Vec(j.at("normal"));
        f.previous = Vec(j.at("point"));
        f.phase = j.at("phase");
        f.impact = j.at("impact");
        f.maxSlip = j.at("slip_m");
        f.penetration = j.at("penetration_m");
        f.residual = j.at("residual_m");
        f.stable = j.at("stable");
        f.contacts = j.at("contacts");
        f.surface = j.at("surface_id").get<std::string>();
    }
    g.body.SetState(g.position, Vec(data.at("body_velocity")));
    BodyFrame(i);
    i.Evaluate();
}
} // namespace Aurora::Motion
