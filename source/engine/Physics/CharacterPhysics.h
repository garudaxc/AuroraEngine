#pragma once

#include "Math/Vector.h"
#include "Physics/PhysicsTypes.h"
#include "Physics/PhysicsWorld.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>

#include <memory>

namespace Aurora
{

struct CharacterPhysicsConfig
{
    float capsuleRadius = 0.32f;
    float capsuleHeight = 1.75f; // Total height including top & bottom hemispheres
    float maxSlopeDeg = 45.0f;
    float maxStepHeight = 0.40f;
    float stickToFloorStepDown = 0.50f;
    float characterPadding = 0.02f;
    float predictiveContactDistance = 0.10f;
    float gravity = -19.0f; // Aurora Z-up downward acceleration (m/s^2)
};

struct CharacterPhysicsState
{
    Vector3f position = Vector3f::ZERO; // Bottom-center of capsule in Aurora Z-up world space
    Vector3f velocity = Vector3f::ZERO;
    Vector3f groundNormal = Vector3f::UNIT_Z;
    float slopeAngleDeg = 0.0f;
    bool grounded = true;
    bool onSteepGround = false;
    bool supported = true;
};

// Engine-level wrapper over JPH::CharacterVirtual operating in Aurora right-handed Z-up coordinates.
class CharacterPhysics
{
public:
    CharacterPhysics();
    ~CharacterPhysics();

    CharacterPhysics(const CharacterPhysics&) = delete;
    CharacterPhysics& operator=(const CharacterPhysics&) = delete;

    bool Initialize(PhysicsWorld& world,
        const CharacterPhysicsConfig& config,
        const Vector3f& initialPosition = Vector3f::ZERO);
    void Shutdown();
    bool IsInitialized() const { return world_ != nullptr && character_ != nullptr; }

    void ApplyConfig(const CharacterPhysicsConfig& config);
    const CharacterPhysicsConfig& Config() const { return config_; }

    // Teleports character and deterministically refreshes world contacts & ground state.
    void SetState(const Vector3f& position, const Vector3f& velocity);

    // Projects desired velocity away from steep contacts (slope > maxSlopeDeg) when on steep ground.
    Vector3f CancelVelocityTowardsSteepSlopes(const Vector3f& desiredVelocity) const;

    // Steps Jolt CharacterVirtual::ExtendedUpdate (sweep + collide-and-slide + walk stairs + stick to floor).
    void Step(float dt,
        const Vector3f& desiredVelocity,
        bool allowStickToFloor,
        bool allowWalkStairs);

    const CharacterPhysicsState& State() const { return state_; }
    JPH::CharacterVirtual* NativeCharacter() { return character_.GetPtr(); }
    const JPH::CharacterVirtual* NativeCharacter() const { return character_.GetPtr(); }

private:
    JPH::ShapeRefC BuildCapsuleShape(const CharacterPhysicsConfig& cfg) const;
    void SyncStateFromJolt();

    PhysicsWorld* world_ = nullptr;
    CharacterPhysicsConfig config_{};
    JPH::Ref<JPH::CharacterVirtual> character_;
    CharacterPhysicsState state_{};
};

} // namespace Aurora
