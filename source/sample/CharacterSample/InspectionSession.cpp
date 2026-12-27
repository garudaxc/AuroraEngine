#include "InspectionSession.h"

#include "Core/Log.h"
#include "Core/SimulationControl.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace CharacterSample
{
using namespace Aurora;
using json = nlohmann::json;

InspectionSession::InspectionSession(Scene& scene, PhysicsWorld& physics, CharacterController& controller,
    CharacterLocomotion& locomotion)
    : scene_(scene), physics_(physics), controller_(controller), locomotion_(locomotion),
      motion_(scene, physics, 13019)
#if GA_ENABLE_AUDIO
    , sound_(scene, &physics)
#endif
{
}

std::string InspectionSession::Instance(const char* path) const
{
    if (auto* node = scene_.FindByPath(path))
        if (auto* binding = node->GetComponent<Motion::Binding>())
            return binding->identity;
    return {};
}

bool InspectionSession::Initialize(const Animation::Skeleton& skeleton, const std::filesystem::path& catalog,
    AgentServer* server, bool offline, std::string& error)
{
    // Match the Xbot chains with or without a namespace prefix.
    auto joint = [&](const std::string& suffix) {
        for (const auto& j : skeleton.Joints())
            if (j.name.size() >= suffix.size() && j.name.compare(j.name.size() - suffix.size(), suffix.size(), suffix) == 0)
                return j.name;
        return suffix;
    };
    Motion::HumanoidRig rig;
    rig.arm = {joint("RightArm"), joint("RightForeArm"), joint("RightHand")};
    rig.leg = {joint("LeftUpLeg"), joint("LeftLeg"), joint("LeftFoot")};
    if (!pose_.Bind(skeleton, rig, error) || !motion_.Sync(error))
        return false;

    auto& hooks = motion_.hooks;
    hooks.collectActors = [this](uint64_t, std::vector<Motion::Capsule>& actors) {
        if (auto* actor = scene_.FindByPath("/Character"))
            actors.push_back({actor->Id(), controller_.Position(),
                controller_.config.capsuleRadius, controller_.config.capsuleHeight});
    };
    hooks.manualInput = [this](const std::string& id, Motion::Input& input) {
        if (IsWalker() && id == Instance("/Walker"))
        {
            input.forward = move_.moveForward;
            input.turn = -move_.moveRight;
        }
    };
    hooks.updateActors = [this](uint64_t, float dt, const std::vector<Motion::Capsule>& actors) {
        UpdateActor(dt, actors);
    };
#if GA_ENABLE_AUDIO
    if (!sound_.mixer.Mount(catalog, error))
        return false;
    std::string deviceError;
    if (!offline && !sound_.mixer.OpenDevice(deviceError) && GLog)
        GLog->Warning("Inspection audio device unavailable: %s", deviceError.c_str());
    hooks.onEvent = [this](const Motion::Event& e) { sound_.Event(e); };
    hooks.servo = [this](const std::string& tag, const Vector3f& pos, float speed, NodeId node) {
        sound_.Servo(tag, pos, speed, node);
    };
    hooks.afterTick = [this, offline](uint64_t) {
        auto* cam = scene_.FindPrimaryCamera();
        if (!cam)
            return;
        Audio::Listener listener;
        listener.position = cam->GetEye();
        listener.forward = cam->GetForward();
        listener.right = cam->GetRight();
        if (listenerValid_)
            listener.velocity = (listener.position - lastEye_) * float(1.0 / Motion::StepSeconds);
        lastEye_ = listener.position;
        listenerValid_ = true;
        std::string reason;
        if (!sound_.Tick(listener, offline || SimulationControl::Get().IsPaused(), reason, &motion_))
            throw std::runtime_error(reason);
    };
    if (server)
        audioCommands_ = std::make_unique<Audio::Commands>(*server, sound_.mixer);
#else
    (void)catalog;
    (void)offline;
#endif
    if (server)
        motionCommands_ = std::make_unique<Motion::Commands>(*server, motion_);
    return true;
}

void InspectionSession::SwitchActor()
{
    const auto id = Instance("/Walker");
    if (!id.empty())
        motion_.Release(id);
    walkerSelected_ = !IsWalker() && !id.empty();
    move_ = {};
    ResetListener();
}

Vector3f InspectionSession::FollowTarget(float humanHeight) const
{
    Transform walker;
    if (IsWalker() && motion_.Anchor(Instance("/Walker"), "", walker))
        return walker.GetTranslation() + Vector3f(0, 0, .67f);
    return controller_.Position() + Vector3f(0, 0, humanHeight);
}

void InspectionSession::ToggleDoor(std::string& error)
{
    auto* cargo = scene_.FindByPath("/Cargo");
    auto* binding = cargo ? cargo->GetComponent<Motion::Binding>() : nullptr;
    Transform door;
    if (!binding || !motion_.Anchor(binding->identity, "door.face", door))
        return;
    const Vector3f eye = FollowTarget(1.32f);
    const auto ray = door.GetTranslation() - eye;
    if (ray.Length() > 3.5f)
        return;
    PhysicsHit hit;
    if (ray.Length() > .02f && physics_.Raycast(eye, ray, ray.Length() - .02f, kPhysicsMaskWorld, hit, InvalidNodeId, true))
    {
        auto* node = scene_.FindById(hit.nodeId);
        while (node && node != cargo)
            node = node->Parent();
        if (!node)
            return;
    }
    const float value = binding->controls.value("open", 0.f);
    Motion::SetControls(*cargo, {{"open", value > .5f ? 0.f : 1.f}}, error);
}

void InspectionSession::SyncOutput()
{
#if GA_ENABLE_AUDIO
    const auto& sim = SimulationControl::Get();
    sound_.mixer.PauseOutput(sim.IsPaused());
    sound_.mixer.SetOutputRate(sim.TimeScale());
#endif
}

bool InspectionSession::Advance(float dt, const CharacterMoveInput& move, std::string& error)
{
    // Preserve an edge until the first fixed tick, even at >60 rendering FPS.
    bool jump = move_.jumpPressed || move.jumpPressed;
    move_ = move;
    move_.jumpPressed = jump;
    SyncOutput();
    return motion_.Advance(dt, SimulationControl::Get().IsPaused(), error);
}

void InspectionSession::UpdateActor(float dt, const std::vector<Motion::Capsule>& actors)
{
    auto before = controller_.CaptureState();
    controller_.Update(IsWalker() ? CharacterMoveInput{} : move_, dt);
    move_.jumpPressed = false;
    // CharacterVirtual and the gait capsule both move by queries. The walker
    // has already avoided the human this tick, so guard the reverse direction.
    auto* actor = scene_.FindByPath("/Character");
    for (const auto& a : actors)
    {
        if (actor && actor->Id() == a.node)
            continue;
        auto d = controller_.Position() - a.base;
        auto prev = before.position - a.base;
        float radius = controller_.config.capsuleRadius + a.radius;
        if (d.z < a.height && d.z > -controller_.config.capsuleHeight &&
            std::hypot(d.x, d.y) < std::min(radius, std::hypot(prev.x, prev.y)))
        {
            before.velocity.x = before.velocity.y = 0;
            controller_.RestoreState(before);
            break;
        }
    }
    locomotion_.Update(controller_, dt);
    if (!Pose(publish(dt), dt))
        throw std::runtime_error("Could not solve inspection pose");
}

bool InspectionSession::Pose(const Matrix4f& world, float dt)
{
    auto& blender = locomotion_.Blender();
    if (!blender.CurrentClip())
        return true;
    Motion::PoseGoals goals;
    goals.grounded = controller_.IsGrounded();
    const float yaw = controller_.FacingYaw();
    goals.forward = Vector3f(std::cos(yaw), std::sin(yaw), 0);
    Transform face;
    if (!IsWalker() && goals.grounded && motion_.Anchor(Instance("/Cargo"), "door.face", face))
    {
        Matrix4f m;
        MatrixMultiply(m, blender.JointMatrices().at(pose_.Hand().joints[0]), world);
        const Vector3f shoulder(m._41, m._42, m._43);
        const auto toDoor = face.GetTranslation() - shoulder;
        const auto right = goals.forward.Cross(Vector3f::UNIT_Z);
        const auto distance = toDoor.Length();
        if (distance > .05f && distance < 3.5f && goals.forward.Dot(toDoor) > distance * .45f)
        {
            goals.handWeight = 1;
            goals.handTarget = shoulder + toDoor * std::min(1.f, .46f / distance);
            goals.elbowPole = shoulder + right * .35f - Vector3f::UNIT_Z * .37f;
        }
    }
    return pose_.Update(blender, world, physics_, goals, dt);
}

const std::vector<Matrix4f>& InspectionSession::Matrices() const
{
    return pose_.Matrices(locomotion_.Blender());
}

json InspectionSession::Status() const
{
    return {{"controlled", IsWalker() ? "walker" : "human"}, {"tick", motion_.Tick()},
            {"right_hand_weight", pose_.Hand().weight}, {"left_foot_weight", pose_.Foot().weight}};
}

json InspectionSession::WalkerState() const
{
    auto state = motion_.Inspect(Instance("/Walker"));
    if (!state.contains("gait"))
        return nullptr;
    return std::move(state["gait"]);
}

json InspectionSession::Capture() const
{
    json data = {{"walker", walkerSelected_}, {"motion", motion_.Capture()}, {"pose", pose_.Capture()},
        {"pending_jump", move_.jumpPressed}};
#if GA_ENABLE_AUDIO
    data["audio"] = sound_.Capture();
    if (listenerValid_)
        data["eye"] = {lastEye_.x, lastEye_.y, lastEye_.z};
#endif
    return data;
}

bool InspectionSession::RestoreMotion(const json& state, std::string& error)
{
    walkerSelected_ = state.at("walker");
    move_ = {};
    move_.jumpPressed = state.value("pending_jump", false);
    return motion_.Restore(state.at("motion"), error);
}

bool InspectionSession::RestorePoseAndAudio(const json& state, std::string& error)
{
    if (!pose_.Restore(state.at("pose"), error))
        return false;
#if GA_ENABLE_AUDIO
    if (!sound_.Restore(state.at("audio"), error))
        return false;
    listenerValid_ = state.contains("eye");
    if (listenerValid_)
    {
        const auto& eye = state.at("eye");
        lastEye_ = Vector3f(eye.at(0), eye.at(1), eye.at(2));
    }
#endif
    if (!Pose(publish(0), 0))
    {
        error = "Could not restore inspection pose";
        return false;
    }
    return true;
}
} // namespace CharacterSample
