#include "Motion/MotionDetail.h"
#include "Scene/ColliderComponent.h"
#include "Scene/SceneComponents.h"
#include <algorithm>
#include <cmath>

namespace Aurora::Motion
{
Transform Instance::Frame(size_t index, float value) const
{
    const auto& joint = rig->rig[index];
    Transform drive;
    if (joint.slider)
        drive.SetTranslation(joint.axis * value);
    else
        drive.SetRotation(Quaternionf(joint.axis, value * Rad));
    return Compose(Compose(drive, joint.rest), pose[joint.parent]);
}

Transform Instance::Socket(const std::string& path) const
{
    const auto& s = rig->sockets.at(path);
    return Compose(Compose(s.offset, pose[s.joint]), root);
}

void Instance::Evaluate()
{
    pose[0] = bodyPose;
    for (size_t n = 1; n < pose.size(); ++n)
        pose[n] = Frame(n, values[n]);
}

void Instance::Publish(Scene& scene, PhysicsWorld& world) const
{
    const auto& bounds = rig->lodSphere;
    const auto center = bodyPose.TransformPoint({bounds.x, bounds.y, bounds.z});
    // Every draw, including separately batched lettering, uses the same root-relative LOD origin.
    for (auto& o : rig->outputs)
    {
        auto* child = scene.FindById(o.node);
        if (!child || (!o.joint && !gait))
            continue;
        const auto local = Compose(o.offset, pose[o.joint]);
        const auto desired = Compose(local, rig->placement);
        child->SetSimulatedLocalTransform(desired);
        if (o.proxy)
        {
            world.SetKinematicPose(o.node, Compose(local, root));
        }
        else if (auto* model = child->GetComponent<ModelComponent>())
        {
            auto c = local.Inverse().TransformPoint(center);
            model->prefabLodSphere_ = {c.x, c.y, c.z, bounds.w};
        }
    }
}

void Integrate(const Driver& d, DriveState& s, const Control& control, float value)
{
    float x = std::clamp((value - control.lo) / (control.hi - control.lo), 0.f, 1.f);
    for (size_t k = 1; k < d.curve.size(); ++k)
    {
        auto [a, lo] = d.curve[k - 1];
        auto [b, hi] = d.curve[k];
        if (x <= b)
        {
            x = lo + (hi - lo) * (x - a) / (b - a);
            break;
        }
    }
    const float target = d.from + (d.to - d.from) * x;
    if (target != s.target || s.blocked)
    {
        s.start = s.position;
        s.target = target;
        s.elapsed = 0;
    }
    constexpr float h = float(StepSeconds);
    s.elapsed += h;
    float proposed;
    if (d.response == Driver::Response::Spring)
    {
        // Backward Euler for the damped oscillator; no variable-frame integration.
        const float w = 6.2831853f * d.frequency;
        s.velocity = (s.velocity + h * w * w * (target - s.position)) / (1 + 2 * h * d.damping * w + h * h * w * w);
        proposed = s.position + s.velocity * h;
    }
    else
    {
        float t = d.duration > 0 ? std::min(1.f, s.elapsed / d.duration) : 1.f;
        if (d.response == Driver::Response::Smooth)
            t = t * t * (3 - 2 * t);
        proposed = s.start + (target - s.start) * t;
        s.velocity = (proposed - s.position) / h;
    }
    s.velocity = std::clamp(s.velocity, -d.speed, d.speed);
    s.position += s.velocity * h;
    const float epsilon = d.slider ? .00001f : .001f;
    if (std::abs(target - s.position) <= epsilon && std::abs(s.velocity) < epsilon * 20)
    {
        s.position = target;
        s.velocity = 0;
    }
}

namespace
{
// In box space the squared distance from a segment point to the AABB is convex.
// Its derivative is monotone, including the flat portion inside the box.
float CapsuleDepth(const Vector3f& center, const Quaternionf& rotation, const Vector3f& h, const Capsule& c)
{
    auto inv = rotation.Inverse();
    const auto a = inv.Transform(c.base + Vector3f::UNIT_Z * c.radius - center);
    const auto v = inv.Transform(Vector3f::UNIT_Z * std::max(0.f, c.height - 2 * c.radius));
    float lo = 0, hi = 1;
    Vector3f delta;
    for (int k = 0; k < 20; ++k)
    {
        const float t = (lo + hi) * .5f;
        const auto p = a + v * t;
        for (int n = 0; n < 3; ++n)
            delta[n] = p[n] - std::clamp(p[n], -h[n], h[n]);
        if (v.Dot(delta) < 0)
            lo = t;
        else
            hi = t;
    }
    return c.radius - delta.Length();
}

class Travel
{
public:
    Travel(const Instance& i, const Driver& d, PhysicsWorld& world, const std::vector<Capsule>& actors)
        : actor_(i), driver_(d), world_(world), actors_(actors)
    {
    }

    float Safe(float begin, float end)
    {
        if (begin == end)
            return end;
        // In case a scene edit put an actor into the leaf, allow only separating
        // travel. A tight margin here also lets the user reverse at first contact.
        float depth = 0;
        const bool overlapping = Collision(begin, 0, depth);
        if (overlapping)
        {
            const NodeId previous = hit;
            float value = begin;
            for (int k = 1; k <= 16; ++k)
            {
                const float next = begin + (end - begin) * (k / 16.f);
                float amount = 0;
                if (!Collision(next, 0, amount))
                    return Segment(next, end, 0);
                if (hit != previous || amount >= depth - 1.e-6f)
                    return value;
                value = next;
                depth = amount;
            }
            return end;
        }
        return Segment(begin, end, 0);
    }
    uint32_t queries = 0;
    NodeId hit = InvalidNodeId;

private:
    float Segment(float begin, float end, int level)
    {
        if (queries >= 128)
            return begin;
        float unused = 0;
        const float mid = (begin + end) * .5f;
        if (!Collision(mid, std::abs(end - begin), unused))
            return end;
        if (level >= 15 || std::abs(end - begin) < (driver_.slider ? .00005f : .001f))
            return begin;
        float result = Segment(begin, mid, level + 1);
        return result == mid ? Segment(mid, end, level + 1) : result;
    }

    bool Collision(float value, float range, float& depth)
    {
        const auto frame = Compose(actor_.Frame(driver_.joint, value), actor_.root);
        const float scale = frame.GetScale().x;
        const auto axis = actor_.rig->rig[driver_.joint].axis;
        for (auto index : driver_.proxies)
        {
            const auto& o = actor_.rig->outputs[index];
            const auto* col = actor_.colliders.at(index);
            const auto box = Compose(o.offset, frame);
            auto h = col->boxHalfExtents_ * scale;
            const auto center = box.TransformPoint(col->localOffset_);
            if (range > 0)
            {
                const auto p = o.offset.TransformPoint(col->localOffset_) * scale;
                const float radius = (p - axis * p.Dot(axis)).Length() + h.Length();
                // Bound each projected displacement from the mid-angle box.
                // In particular a vertical-axis hinge never gets inflated in Z.
                const auto localAxis = o.offset.GetRotation().Inverse().Transform(axis);
                for (int n = 0; n < 3; ++n)
                {
                    const float q = std::abs(localAxis[n]);
                    h[n] += driver_.slider
                                ? scale * range * .5f * q
                                : 2 * radius * std::sin(range * Rad * .25f) * std::sqrt(std::max(0.f, 1 - q * q));
                }
            }
            ++queries;
            PhysicsHit obstacle;
            if (world_.OverlapBox(center, box.GetRotation(), h, actor_.ignored, obstacle))
            {
                hit = obstacle.nodeId;
                depth = obstacle.distance;
                return true;
            }
            for (const auto& capsule : actors_)
            {
                if (capsule.node == actor_.node)
                    continue;
                depth = CapsuleDepth(center, box.GetRotation(), h, capsule);
                if (depth >= 0)
                {
                    hit = capsule.node;
                    return true;
                }
            }
        }
        return false;
    }

    const Instance& actor_;
    const Driver& driver_;
    PhysicsWorld& world_;
    const std::vector<Capsule>& actors_;
};
} // namespace

void StepDrivers(Instance& i, PhysicsWorld& world, const std::vector<Capsule>& actors, const Emitter& emit)
{
    for (size_t n = 0; n < i.plan.drivers.size(); ++n)
    {
        const auto& d = i.plan.drivers[n];
        auto& s = i.drives[n];
        const auto& joint = i.rig->rig[d.joint];
        const float before = s.position;
        const bool blocked = s.blocked;
        const auto& controls = i.input.controls;
        float input = controls.contains(d.input) ? controls.at(d.input).get<float>() : i.controls.at(d.input);
        Integrate(d, s, i.plan.controls.at(d.input), input);
        const float wanted = std::clamp(s.position, joint.minimum, joint.maximum);
        if (s.position != wanted)
            s.velocity = 0;
        s.position = wanted;
        s.blocked = false;
        if (d.collision)
        {
            Travel travel(i, d, world, actors);
            s.position = travel.Safe(before, wanted);
            s.queries = travel.queries;
            s.blocked = s.position != wanted;
            s.obstruction = s.blocked ? travel.hit : InvalidNodeId;
            if (s.blocked)
                s.velocity = 0;
        }
        i.values[d.joint] = s.position;
        // The event anchor is resolved after all controllers have committed the pose.
        auto fire = [&](const std::string& id, const std::string& cue, const std::string& anchor)
        {
            Event e;
            e.node = i.node;
            e.source = d.path;
            e.id = id;
            e.cue = cue;
            e.speed = std::abs(s.velocity);
            e.anchor = anchor.empty() ? d.path : anchor;
            emit(e);
        };
        auto transition = [&](const char* name)
        {
            fire(name, {}, {});
            for (auto& rule : i.plan.rules)
                if (rule.source == d.id && rule.condition == name)
                    fire(rule.id, rule.cue, rule.anchor);
        };
        if (s.blocked != blocked)
            transition(s.blocked ? "blocked" : "unblocked");
        if (!s.started && (s.position != before || s.blocked))
        {
            s.started = true;
            transition("drive_started");
        }
        if (s.started && !s.blocked && s.position == s.target && s.velocity == 0)
        {
            s.started = false;
            transition("settled");
        }
        for (size_t k = 0; k < i.plan.rules.size(); ++k)
        {
            const auto& rule = i.plan.rules[k];
            if (rule.source != d.id || rule.condition != "settled_closed")
                continue;
            auto& latch = i.latches[k];
            if (std::abs(s.position - d.from) >= rule.leave)
                latch.armed = true;
            if (!latch.armed || s.blocked || s.target != d.from || std::abs(s.position - d.from) > rule.enter ||
                std::abs(s.velocity) > rule.speed)
            {
                latch.stable = 0;
                continue;
            }
            if (++latch.stable >= rule.ticks)
            {
                latch = {};
                fire(rule.id, rule.cue, rule.anchor);
            }
        }
    }
    i.Evaluate();
}
} // namespace Aurora::Motion
