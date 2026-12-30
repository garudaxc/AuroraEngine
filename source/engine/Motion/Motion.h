#pragma once
#include "Scene/Procedural/ProceduralPrefab.h"
#include "Core/CheckpointRegistry.h"

#include <deque>
#include <functional>

namespace Aurora
{
class PhysicsWorld;
class InputState;
class AgentServer;
namespace Motion
{
using Json = nlohmann::json;
constexpr double StepSeconds = 1.0 / 60.0;
constexpr float Rad = 0.01745329251994329577f;
constexpr float Deg = 1.0f / Rad;

// Local collider supplied by the host (CharacterVirtual is not a Jolt body).
struct Capsule
{
    NodeId node = InvalidNodeId;
    Vector3f base = Vector3f::ZERO;
    float radius = .32f, height = 1.75f;
};

struct Event
{
    uint64_t tick = 0, sequence = 0, seed = 0;
    std::string instance, source, id, cue, surface, anchor;
    NodeId node = InvalidNodeId;
    Vector3f position = Vector3f::ZERO;
    float speed = 0;
    Json Describe() const;
};

struct Input
{
    std::string instance;
    uint64_t tick = 0; // zero means next
    uint32_t duration = 1;
    float forward = 0, turn = 0;
    Json controls = Json::object();
};

// Sample a held-key snapshot inside Hooks::manualInput. Focus, UI capture,
// player selection and edge actions belong to the host. Positive turn is left.
Input KeyboardDrive(const InputState& keys);

// Both Agent and native game code can author the same components without
// storing transient velocities, poses or Jolt handles in the scene.
class Binding final : public SceneComponent
{
public:
    static const TypeDesc& StaticTypeDesc();
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    std::unique_ptr<SceneComponent> Clone() const override;
    void OnAttach(SceneNode& node) override;
    Json Serialize(AgentDetailLevel detail) const override;
    bool Deserialize(const Json& data, std::string& error) override;
    bool ApplyPatch(const Json& patch, bool dryRun, std::string& error) override;
    std::string asset, identity;
    Json controls = Json::object();
};

bool Define(Scene& scene, const std::string& name, const Json& definition, std::string& error);
bool Bind(SceneNode& root, const std::string& motion, const Json& values, std::string& error);
bool SetControls(SceneNode& root, const Json& values, std::string& error);
bool ValidateScene(const Scene& scene, std::string& error);
bool Validate(const Json& definition, const PrefabAssembly* assembly, std::string& error);
bool Conflicts(const SceneNode& root, const Json& edit, std::string& error);
Json Schema();

struct Hooks
{
    // Input is sampled once per substep. An embedding game owns its root controller.
    std::function<void(uint64_t, std::vector<Capsule>&)> collectActors;
    std::function<void(const std::string&, Input&)> manualInput;
    std::function<void(uint64_t, float, const std::vector<Capsule>&)> updateActors;
    std::function<void(const Event&)> onEvent;
    std::function<void(uint64_t)> afterTick;
    std::function<void(const std::string&, const Vector3f&, float, NodeId)> servo;
};

class Runtime
{
public:
    Runtime(Scene& scene, PhysicsWorld& physics, uint64_t seed = 1);
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    Hooks hooks;
    bool Sync(std::string& error);
    bool Advance(double seconds, bool explicitStep, std::string& error);
    bool Submit(Input input, std::string& error);
    void Release(const std::string& instance);
    uint64_t Tick() const;
    uint64_t Epoch() const;
    bool HasInput(const std::string& instance, uint64_t tick) const;
    bool Anchor(const std::string& instance, const std::string& path, Transform& world) const;
    Json Status() const;
    Json Inspect(const std::string& instance, bool full = false) const;
    Json Events(uint64_t epoch = 0, uint64_t cursor = 0, size_t limit = 64, const std::string& instance = {}) const;
    Json Capture() const;
    bool Restore(const Json& state, std::string& error);
    bool Preview(const std::string& instance, const Json& controls, uint32_t steps, Json& out,
                 std::string& error) const;
    // The caller owns the provider. Register it in the Dependent phase after scene restore.
    CheckpointProvider Checkpoint();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace Motion
} // namespace Aurora
