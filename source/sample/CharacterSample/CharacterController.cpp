#include "CharacterController.h"
#include "Physics/PhysicsWorld.h"

#include <algorithm>
#include <cmath>

namespace CharacterSample
{
namespace
{

float WrapAngle(float angle)
{
    constexpr float twoPi = 2.0f * Aurora::Mathf::PI;
    while (angle > Aurora::Mathf::PI)
        angle -= twoPi;
    while (angle < -Aurora::Mathf::PI)
        angle += twoPi;
    return angle;
}

float MoveTowardsAngle(float current, float target, float maxDelta)
{
    const float diff = WrapAngle(target - current);
    if (std::abs(diff) <= maxDelta)
        return target;
    return WrapAngle(current + (diff >= 0.0f ? maxDelta : -maxDelta));
}

} // namespace

Aurora::CharacterPhysicsConfig CharacterController::BuildPhysicsConfig() const
{
    Aurora::CharacterPhysicsConfig cfg;
    cfg.capsuleRadius = config.capsuleRadius;
    cfg.capsuleHeight = config.capsuleHeight;
    cfg.maxSlopeDeg = config.maxSlopeDeg;
    cfg.maxStepHeight = config.maxStepHeight;
    cfg.stickToFloorStepDown = config.stickToFloorStepDown;
    cfg.gravity = config.gravity;
    return cfg;
}

void CharacterController::AttachPhysics(Aurora::PhysicsWorld* world)
{
    world_ = world;
    if (world_ && world_->IsInitialized())
    {
        physics_.Initialize(*world_, BuildPhysicsConfig(), position_);
        const auto& st = physics_.State();
        position_ = st.position;
        groundNormal_ = st.groundNormal;
        slopeAngleDeg_ = st.slopeAngleDeg;
        grounded_ = st.grounded;
        sliding_ = st.onSteepGround;
    }
    else
    {
        physics_.Shutdown();
    }
}

void CharacterController::DetachPhysics()
{
    physics_.Shutdown();
    world_ = nullptr;
}

void CharacterController::Reset(const Aurora::Vector3f& pos, float yaw)
{
    position_ = pos;
    velocity_ = Aurora::Vector3f::ZERO;
    facingYaw_ = WrapAngle(yaw);
    justJumped_ = false;
    justLanded_ = false;
    wantsSprint_ = false;
    jumpBufferTimer_ = 0.0f;
    landingTimer_ = 0.0f;

    if (physics_.IsInitialized())
    {
        physics_.ApplyConfig(BuildPhysicsConfig());
        physics_.SetState(position_, Aurora::Vector3f::ZERO);
        const auto& st = physics_.State();
        position_ = st.position;
        velocity_ = st.velocity;
        groundNormal_ = st.groundNormal;
        slopeAngleDeg_ = st.slopeAngleDeg;
        grounded_ = st.grounded;
        sliding_ = st.onSteepGround;
    }
    else
    {
        position_.z = (std::max)(0.0f, position_.z);
        grounded_ = position_.z <= 1e-4f;
        if (grounded_)
            position_.z = 0.0f;
        groundNormal_ = Aurora::Vector3f::UNIT_Z;
        slopeAngleDeg_ = 0.0f;
        sliding_ = false;
    }

    coyoteTimer_ = grounded_ ? config.coyoteTime : 0.0f;
}

float CharacterController::HorizontalSpeed() const
{
    return std::hypot(velocity_.x, velocity_.y);
}

CharacterControllerState CharacterController::CaptureState() const
{
    return CharacterControllerState{
        position_,
        velocity_,
        facingYaw_,
        grounded_,
        justJumped_,
        justLanded_,
        wantsSprint_,
        coyoteTimer_,
        jumpBufferTimer_,
        landingTimer_,
        groundNormal_,
        slopeAngleDeg_,
        sliding_,
    };
}

void CharacterController::RestoreState(const CharacterControllerState& state)
{
    position_ = state.position;
    velocity_ = state.velocity;
    facingYaw_ = WrapAngle(state.facingYaw);
    grounded_ = state.grounded;
    justJumped_ = state.justJumped;
    justLanded_ = state.justLanded;
    wantsSprint_ = state.wantsSprint;
    coyoteTimer_ = state.coyoteTimer;
    jumpBufferTimer_ = state.jumpBufferTimer;
    landingTimer_ = state.landingTimer;
    groundNormal_ = state.groundNormal;
    slopeAngleDeg_ = state.slopeAngleDeg;
    sliding_ = state.sliding;

    if (physics_.IsInitialized())
    {
        physics_.ApplyConfig(BuildPhysicsConfig());
        physics_.SetState(position_, velocity_);
        const auto& st = physics_.State();
        position_ = st.position;
        groundNormal_ = st.groundNormal;
        slopeAngleDeg_ = st.slopeAngleDeg;
    }
}

void CharacterController::Update(const CharacterMoveInput& input, float dt)
{
    justJumped_ = false;
    justLanded_ = false;
    wantsSprint_ = input.sprint;
    if (dt <= 0.0f)
        return;

    if (input.jumpPressed)
        jumpBufferTimer_ = config.jumpBufferTime;
    else
        jumpBufferTimer_ = (std::max)(0.0f, jumpBufferTimer_ - dt);

    if (grounded_ && !sliding_)
        coyoteTimer_ = config.coyoteTime;
    else
        coyoteTimer_ = (std::max)(0.0f, coyoteTimer_ - dt);

    if (landingTimer_ > 0.0f)
        landingTimer_ = (std::max)(0.0f, landingTimer_ - dt);

    // Desired horizontal direction from camera XY basis
    Aurora::Vector3f fwd = input.cameraForwardXY;
    fwd.z = 0.0f;
    if (fwd.LengthSQ() > 1e-6f) fwd.Normalize(); else fwd = {0.0f, -1.0f, 0.0f};

    Aurora::Vector3f right = input.cameraRightXY;
    right.z = 0.0f;
    if (right.LengthSQ() > 1e-6f) right.Normalize(); else right = {-1.0f, 0.0f, 0.0f};

    Aurora::Vector3f moveDir = fwd * input.moveForward + right * input.moveRight;
    const float moveLenSq = moveDir.LengthSQ();
    const bool hasMoveInput = moveLenSq > 1e-4f;
    if (hasMoveInput)
        moveDir /= std::sqrt(moveLenSq);
    else
        moveDir = Aurora::Vector3f::ZERO;

    const float targetSpeed = hasMoveInput ? (input.sprint ? config.runSpeed : config.walkSpeed) : 0.0f;
    Aurora::Vector3f targetVel = moveDir * targetSpeed;

    if (hasMoveInput)
    {
        const float desiredYaw = std::atan2(moveDir.y, moveDir.x);
        facingYaw_ = MoveTowardsAngle(facingYaw_, desiredYaw, config.turnSpeedRad * dt);
    }

    // Analytic fallback path when no PhysicsWorld is attached (preserves legacy unit tests)
    if (!physics_.IsInitialized())
    {
        Aurora::Vector3f horizVel(velocity_.x, velocity_.y, 0.0f);
        const float baseRate = hasMoveInput ? config.groundAccel : config.groundDecel;
        const float accel = grounded_ ? baseRate : (baseRate * config.airControl);
        const Aurora::Vector3f diff = targetVel - horizVel;
        const float diffLen = diff.Length();
        const float maxChange = accel * dt;
        if (diffLen <= maxChange || diffLen < 1e-6f)
            horizVel = targetVel;
        else
            horizVel += diff * (maxChange / diffLen);

        velocity_.x = horizVel.x;
        velocity_.y = horizVel.y;

        if (jumpBufferTimer_ > 0.0f && coyoteTimer_ > 0.0f)
        {
            velocity_.z = config.jumpSpeed;
            grounded_ = false;
            coyoteTimer_ = 0.0f;
            jumpBufferTimer_ = 0.0f;
            landingTimer_ = 0.0f;
            justJumped_ = true;
        }

        if (!grounded_)
            velocity_.z += config.gravity * dt;

        position_ += velocity_ * dt;

        if (position_.z <= 0.0f)
        {
            const bool wasAirborne = !grounded_ && velocity_.z < -0.5f;
            position_.z = 0.0f;
            velocity_.z = 0.0f;
            grounded_ = true;
            groundNormal_ = Aurora::Vector3f::UNIT_Z;
            slopeAngleDeg_ = 0.0f;
            sliding_ = false;
            if (wasAirborne)
            {
                justLanded_ = true;
                landingTimer_ = config.landingDuration;
            }
        }
        return;
    }

    // ========================================================================
    // Jolt CharacterVirtual Kinematic Physics Path (M1.4)
    // ========================================================================
    physics_.ApplyConfig(BuildPhysicsConfig());
    const bool prevGrounded = grounded_;
    const float prevVelZ = velocity_.z;

    if (sliding_)
    {
        // Steep slope (> maxSlopeDeg): block uphill climb input and slide along slope tangent under gravity.
        Aurora::Vector3f downhillXY(groundNormal_.x, groundNormal_.y, 0.0f);
        if (downhillXY.LengthSQ() > 1e-6f)
        {
            downhillXY.Normalize();
            const float uphillDot = targetVel.Dot(downhillXY);
            if (uphillDot < 0.0f)
                targetVel -= downhillXY * uphillDot;
        }

        // Blend lateral steering gently while applying tangential gravity down the steep face.
        const Aurora::Vector3f gravVec(0.0f, 0.0f, config.gravity);
        const Aurora::Vector3f slideAccel = gravVec - groundNormal_ * gravVec.Dot(groundNormal_);
        velocity_ += slideAccel * dt;

        Aurora::Vector3f steerVel(velocity_.x, velocity_.y, 0.0f);
        const float steerRate = config.groundAccel * 0.25f * dt;
        const Aurora::Vector3f lateralTarget = targetVel - downhillXY * (std::max)(0.0f, targetVel.Dot(downhillXY));
        steerVel.x += std::clamp(lateralTarget.x - steerVel.x, -steerRate, steerRate) * 0.35f;
        steerVel.y += std::clamp(lateralTarget.y - steerVel.y, -steerRate, steerRate) * 0.35f;
        velocity_.x = steerVel.x;
        velocity_.y = steerVel.y;
        velocity_ = physics_.CancelVelocityTowardsSteepSlopes(velocity_);
    }
    else
    {
        Aurora::Vector3f horizVel(velocity_.x, velocity_.y, 0.0f);
        const float baseRate = hasMoveInput ? config.groundAccel : config.groundDecel;
        const float accel = grounded_ ? baseRate : (baseRate * config.airControl);
        const Aurora::Vector3f diff = targetVel - horizVel;
        const float diffLen = diff.Length();
        const float maxChange = accel * dt;
        if (diffLen <= maxChange || diffLen < 1e-6f)
            horizVel = targetVel;
        else
            horizVel += diff * (maxChange / diffLen);

        velocity_.x = horizVel.x;
        velocity_.y = horizVel.y;

        if (jumpBufferTimer_ > 0.0f && coyoteTimer_ > 0.0f)
        {
            velocity_.z = config.jumpSpeed;
            grounded_ = false;
            coyoteTimer_ = 0.0f;
            jumpBufferTimer_ = 0.0f;
            landingTimer_ = 0.0f;
            justJumped_ = true;
        }
        else if (grounded_)
        {
            // Keep vertical velocity neutral on walkable ground; StickToFloor handles downhill snapping.
            velocity_.z = 0.0f;
        }
        else
        {
            velocity_.z += config.gravity * dt;
        }
    }

    const bool allowStickToFloor = grounded_ && !justJumped_ && !sliding_ && velocity_.z <= 0.05f;
    const bool allowWalkStairs = (grounded_ || prevGrounded) && !justJumped_ && !sliding_ && hasMoveInput;

    physics_.Step(dt, velocity_, allowStickToFloor, allowWalkStairs);

    const auto& post = physics_.State();
    position_ = post.position;
    velocity_ = post.velocity;
    groundNormal_ = post.groundNormal;
    slopeAngleDeg_ = post.slopeAngleDeg;
    grounded_ = post.grounded && !justJumped_;
    sliding_ = post.onSteepGround && !justJumped_;

    if (grounded_)
    {
        // Suppress sub-millimeter resting jitter when standing on flat ground.
        if (std::abs(position_.z) < 0.002f && std::abs(groundNormal_.z - 1.0f) < 1e-3f)
            position_.z = 0.0f;
        if (velocity_.z < 0.0f)
            velocity_.z = 0.0f;
        if (!prevGrounded && prevVelZ < -0.5f)
        {
            justLanded_ = true;
            landingTimer_ = config.landingDuration;
        }
    }
}

} // namespace CharacterSample
