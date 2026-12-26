#pragma once

#include "Math/Vector.h"
#include "Math/Matrix.h"
#include "Math/MathFunction.h"
#include "Physics/CharacterPhysics.h"

namespace Aurora
{
class PhysicsWorld;
}

namespace CharacterSample
{

struct CharacterMoveInput
{
    float moveForward = 0.0f; // -1..+1 relative to cameraForwardXY
    float moveRight = 0.0f;   // -1..+1 relative to cameraRightXY
    bool sprint = false;
    bool jumpPressed = false;
    Aurora::Vector3f cameraForwardXY{0.0f, -1.0f, 0.0f};
    Aurora::Vector3f cameraRightXY{-1.0f, 0.0f, 0.0f};
};

struct CharacterMotorConfig
{
    float walkSpeed = 2.2f;
    float runSpeed = 5.6f;
    float groundAccel = 18.0f;
    float groundDecel = 22.0f;
    float airControl = 0.45f;
    float turnSpeedRad = 12.0f;
    float jumpSpeed = 6.2f;
    float gravity = -19.0f;
    float coyoteTime = 0.10f;
    float jumpBufferTime = 0.12f;
    float landingDuration = 0.14f;

    // Jolt CharacterVirtual physical dimensions & slope/stair parameters (M1.4)
    float capsuleRadius = 0.32f;
    float capsuleHeight = 1.75f;
    float maxSlopeDeg = 45.0f;
    float maxStepHeight = 0.40f;
    float stickToFloorStepDown = 0.50f;
};

struct CharacterControllerState
{
    Aurora::Vector3f position{0.0f, 0.0f, 0.0f};
    Aurora::Vector3f velocity{0.0f, 0.0f, 0.0f};
    float facingYaw = -Aurora::Mathf::HALF_PI;
    bool grounded = true;
    bool justJumped = false;
    bool justLanded = false;
    bool wantsSprint = false;
    float coyoteTimer = 0.0f;
    float jumpBufferTimer = 0.0f;
    float landingTimer = 0.0f;
    Aurora::Vector3f groundNormal{0.0f, 0.0f, 1.0f};
    float slopeAngleDeg = 0.0f;
    bool sliding = false;
};

class CharacterController
{
public:
    CharacterMotorConfig config;

    // Attaches/detaches a Jolt PhysicsWorld. When nullptr, falls back to analytic z=0 plane mode.
    void AttachPhysics(Aurora::PhysicsWorld* world);
    void DetachPhysics();
    bool HasPhysics() const { return physics_.IsInitialized(); }

    void Reset(const Aurora::Vector3f& pos = Aurora::Vector3f::ZERO, float yaw = -Aurora::Mathf::HALF_PI);
    void Update(const CharacterMoveInput& input, float dt);

    CharacterControllerState CaptureState() const;
    void RestoreState(const CharacterControllerState& state);

    const Aurora::Vector3f& Position() const { return position_; }
    const Aurora::Vector3f& Velocity() const { return velocity_; }
    const Aurora::Vector3f& GroundNormal() const { return groundNormal_; }
    float SlopeAngleDeg() const { return slopeAngleDeg_; }
    bool IsSliding() const { return sliding_; }
    float FacingYaw() const { return facingYaw_; }
    float HorizontalSpeed() const;
    bool IsGrounded() const { return grounded_; }
    bool JustJumped() const { return justJumped_; }
    bool JustLanded() const { return justLanded_; }
    bool IsInLandingRecovery() const { return landingTimer_ > 0.0f; }
    bool WantsSprint() const { return wantsSprint_; }

private:
    Aurora::CharacterPhysicsConfig BuildPhysicsConfig() const;

    Aurora::PhysicsWorld* world_ = nullptr;
    Aurora::CharacterPhysics physics_;

    Aurora::Vector3f position_{0.0f, 0.0f, 0.0f};
    Aurora::Vector3f velocity_{0.0f, 0.0f, 0.0f};
    Aurora::Vector3f groundNormal_{0.0f, 0.0f, 1.0f};
    float slopeAngleDeg_ = 0.0f;
    bool sliding_ = false;
    float facingYaw_ = -Aurora::Mathf::HALF_PI;
    bool grounded_ = true;
    bool justJumped_ = false;
    bool justLanded_ = false;
    bool wantsSprint_ = false;
    float coyoteTimer_ = 0.0f;
    float jumpBufferTimer_ = 0.0f;
    float landingTimer_ = 0.0f;
};

} // namespace CharacterSample
