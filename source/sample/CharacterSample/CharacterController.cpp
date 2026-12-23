#include "CharacterController.h"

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

void CharacterController::Reset(const Aurora::Vector3f& pos, float yaw)
{
    position_ = pos;
    position_.z = (std::max)(0.0f, position_.z);
    velocity_ = Aurora::Vector3f::ZERO;
    facingYaw_ = WrapAngle(yaw);
    grounded_ = position_.z <= 1e-4f;
    if (grounded_)
        position_.z = 0.0f;
    justJumped_ = false;
    justLanded_ = false;
    wantsSprint_ = false;
    coyoteTimer_ = grounded_ ? config.coyoteTime : 0.0f;
    jumpBufferTimer_ = 0.0f;
    landingTimer_ = 0.0f;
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

    if (grounded_)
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
    {
        const float len = std::sqrt(moveLenSq);
        if (len > 1.0f)
            moveDir /= len;
        else
            moveDir /= len;
    }
    else
    {
        moveDir = Aurora::Vector3f::ZERO;
    }

    const float targetSpeed = hasMoveInput ? (input.sprint ? config.runSpeed : config.walkSpeed) : 0.0f;
    const Aurora::Vector3f targetVel = moveDir * targetSpeed;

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

    if (hasMoveInput)
    {
        const float desiredYaw = std::atan2(moveDir.y, moveDir.x);
        facingYaw_ = MoveTowardsAngle(facingYaw_, desiredYaw, config.turnSpeedRad * dt);
    }

    // Jump trigger with coyote time and jump buffer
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

    // Ground plane collision at z = 0
    if (position_.z <= 0.0f)
    {
        const bool wasAirborne = !grounded_ && velocity_.z < -0.5f;
        position_.z = 0.0f;
        velocity_.z = 0.0f;
        grounded_ = true;
        if (wasAirborne)
        {
            justLanded_ = true;
            landingTimer_ = config.landingDuration;
        }
    }
}

} // namespace CharacterSample
