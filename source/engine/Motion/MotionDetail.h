#pragma once
#include "Motion/Motion.h"
#include "Physics/CharacterPhysics.h"
#include <cmath>
#include <algorithm>
#include <stdexcept>

namespace Aurora::Motion
{
inline void Require(bool condition, const std::string& error)
{
    if (!condition)
        throw std::invalid_argument(error);
}
inline void Fields(const Json& obj, std::initializer_list<const char*> fields)
{
    Require(obj.is_object(), "expected object");
    for (auto it = obj.begin(); it != obj.end(); ++it)
        Require(std::find(fields.begin(), fields.end(), it.key()) != fields.end(), "unknown motion field " + it.key());
}
inline float Scalar(const Json& j, const std::string& field, float lo = -1.e6f, float hi = 1.e6f)
{
    Require(j.is_number(), field + ": expected number");
    float value = j.get<float>();
    Require(std::isfinite(value) && value >= lo && value <= hi, field + ": outside range");
    return value;
}
inline float Number(const Json& j, const char* key, float fallback, float lo = -1.e6f, float hi = 1.e6f)
{
    return j.contains(key) ? Scalar(j.at(key), key, lo, hi) : fallback;
}
inline Json V(const Vector3f& v) { return Json::array({v.x, v.y, v.z}); }
inline Vector3f Vec(const Json& v)
{
    Require(v.is_array() && v.size() == 3, "Expected finite vec3");
    return {Scalar(v.at(0), "x"), Scalar(v.at(1), "y"), Scalar(v.at(2), "z")};
}
inline Vector3f Unit(const Vector3f& v, const Vector3f& fallback)
{
    float d = v.LengthSQ();
    return d > 1.e-12f && std::isfinite(d) ? v / std::sqrt(d) : fallback;
}
inline bool Uniform(const Vector3f& s)
{
    return s.x > 1.e-6f && std::abs(s.x - s.y) <= s.x * 1.e-4f && std::abs(s.x - s.z) <= s.x * 1.e-4f;
}
inline Transform Compose(const Transform& a, const Transform& b)
{
    return Transform::FromMatrix(a.GetMatrix() * b.GetMatrix());
}

struct Control
{
    float lo, hi, initial;
};
struct Driver
{
    enum class Response
    {
        Spring,
        Linear,
        Smooth
    };
    std::string id, path, input;
    size_t joint = 0;
    float from = 0, to = 1, speed = 120, frequency = 2.5f, damping = 1, duration = .5f;
    bool slider = false, collision = false;
    Response response = Response::Spring;
    std::vector<std::pair<float, float>> curve;
    std::vector<size_t> proxies;
};
struct Rule
{
    std::string id, source, condition, cue, anchor;
    float enter = .5f, leave = 3.f, speed = 2.f;
    uint32_t ticks = 3;
};
struct Leg
{
    size_t hip, thigh, knee, pad;
    std::string name, tip;
    float bend, upper, lower;
    Vector3f rest;
};
struct GaitConfig
{
    bool enabled = false;
    float radius = .29f, height = .84f, maxSpeed = .65f, turnRate = 1.3f;
    float maxStep = .15f, lift = .13f, period = .78f, maxSlope = 30, reach = .98f;
    std::vector<Leg> legs;
};
struct Plan
{
    std::string prefab;
    std::map<std::string, Control> controls;
    std::vector<Driver> drivers;
    std::vector<Rule> rules;
    GaitConfig gait;
};
struct DriveState
{
    float position = 0, velocity = 0, start = 0, target = 0, elapsed = 0;
    bool started = false, blocked = false;
    NodeId obstruction = InvalidNodeId;
    uint32_t queries = 0;
};
struct Latch
{
    bool armed = false;
    uint32_t stable = 0;
};
struct Foot
{
    enum Mode
    {
        Support,
        Swing,
        Landing,
        Recover
    } mode = Support;
    Vector3f lock = Vector3f::ZERO, from = Vector3f::ZERO, goal = Vector3f::ZERO, normal = Vector3f::UNIT_Z,
             previous = Vector3f::ZERO;
    float phase = 0, impact = 0, maxSlip = 0, penetration = 0, residual = 0;
    uint32_t stable = 0, contacts = 0;
    std::string surface = "default";
};
struct Gait
{
    CharacterPhysics body;
    Vector3f position = Vector3f::ZERO, normal = Vector3f::UNIT_Z;
    float yaw = 0, height = 0, phase = 0, velocity = 0, command = 0, yawRate = 0;
    std::array<Foot, 4> feet{};
    int next = 0;
    bool ready = false, stopped = true;
    uint32_t queries = 0;
    std::string reason;
};
struct Instance
{
    std::string id, asset;
    NodeId node = InvalidNodeId;
    uint64_t build = 0, signature = 0, geometry = 0, sequence = 0;
    Json definition;
    std::shared_ptr<const PrefabAssembly> rig;
    Plan plan;
    std::map<std::string, float> controls;
    std::vector<DriveState> drives;
    std::vector<Latch> latches;
    std::vector<Transform> pose;
    std::vector<float> values;
    std::vector<NodeId> ignored;
    std::map<size_t, const ColliderComponent*> colliders;
    Transform root, bodyPose;
    Input input;
    std::unique_ptr<Gait> gait;
    Transform Frame(size_t joint, float value) const;
    Transform Socket(const std::string& path) const;
    void Evaluate();
    void Publish(Scene& scene, PhysicsWorld& physics) const;
};
using Emitter = std::function<void(Event)>;
Plan Compile(const Json& definition, const PrefabAssembly* assembly);
void CheckControls(const Plan& plan, const Json& values);
void StepDrivers(Instance& i, PhysicsWorld& world, const std::vector<Capsule>& actors, const Emitter& emit);
void Integrate(const Driver& d, DriveState& state, const Control& c, float value);
void CompileGait(Plan& plan, const Json& j, const PrefabAssembly* assembly, std::set<size_t>& writers);
bool InitGait(Instance& i, Scene& scene, PhysicsWorld& world, std::string& error);
void StepGait(Instance& i, Scene& scene, PhysicsWorld& world, const std::vector<Capsule>& actors, const Emitter& emit);
Json GaitState(const Instance& i);
void LoadGait(Instance& i, const Json& data);
} // namespace Aurora::Motion
