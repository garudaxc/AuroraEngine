#include "Core/stdheader.h"
#include "Scene/ThirdPersonCamera.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{

void ThirdPersonCamera::Reset(const Vector3f& target)
{
    smoothedTarget_ = target;
    targetDistance = std::clamp(targetDistance, minDistance, maxDistance);
    distance = targetDistance;
    ClampAngles();
    ComputeEye();
    initialized_ = true;
}

void ThirdPersonCamera::AddLookDelta(float deltaYaw, float deltaPitch)
{
    yaw += deltaYaw;
    pitch += deltaPitch;
    ClampAngles();
}

void ThirdPersonCamera::AddZoomDelta(float wheelSteps)
{
    targetDistance = std::clamp(targetDistance * std::exp(-wheelSteps * 0.12f), minDistance, maxDistance);
}

void ThirdPersonCamera::Update(const Vector3f& desiredTarget, float dt)
{
    ClampAngles();
    targetDistance = std::clamp(targetDistance, minDistance, maxDistance);

    if (!initialized_ || dt <= 0.0f)
    {
        smoothedTarget_ = desiredTarget;
        distance = targetDistance;
        initialized_ = true;
    }
    else
    {
        const float followAlpha = 1.0f - std::exp(-followSmoothRate * dt);
        const float zoomAlpha = 1.0f - std::exp(-zoomSmoothRate * dt);
        smoothedTarget_ += (desiredTarget - smoothedTarget_) * followAlpha;
        distance += (targetDistance - distance) * zoomAlpha;
    }

    ComputeEye();
}

Vector3f ThirdPersonCamera::GetForwardXY() const
{
    Vector3f f(std::cos(yaw), std::sin(yaw), 0.0f);
    if (f.LengthSQ() < 1e-6f)
        return {0.0f, -1.0f, 0.0f};
    f.Normalize();
    return f;
}

Vector3f ThirdPersonCamera::GetRightXY() const
{
    Vector3f r = GetForwardXY().Cross(Vector3f::UNIT_Z);
    if (r.LengthSQ() < 1e-6f)
        return {-1.0f, 0.0f, 0.0f};
    r.Normalize();
    return r;
}

Vector3f ThirdPersonCamera::GetLookDirection() const
{
    const float cp = std::cos(pitch);
    const float sp = std::sin(pitch);
    Vector3f dir(cp * std::cos(yaw), cp * std::sin(yaw), -sp);
    dir.Normalize();
    return dir;
}

Matrix4f ThirdPersonCamera::GetViewMatrix() const
{
    return Matrix4f::LookAtRH(eye_, smoothedTarget_, Vector3f::UNIT_Z);
}

Matrix4f ThirdPersonCamera::GetProjectionMatrix(float aspect) const
{
    return Matrix4f::PerspectiveFovRH(fovRadians, (std::max)(0.1f, aspect), nearPlane, farPlane);
}

Matrix4f ThirdPersonCamera::GetClipToSkyMatrix(float aspect) const
{
    const Matrix4f view = GetViewMatrix();
    const Matrix4f proj = GetProjectionMatrix(aspect);
    return Matrix4f(
        view._11 / proj._11, view._21 / proj._11, view._31 / proj._11, 0.0f,
        view._12 / proj._22, view._22 / proj._22, view._32 / proj._22, 0.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        -view._13, -view._23, -view._33, 1.0f);
}

void ThirdPersonCamera::ClampAngles()
{
    constexpr float twoPi = 2.0f * Mathf::PI;
    pitch = std::clamp(pitch, minPitch, maxPitch);
    while (yaw > Mathf::PI)
        yaw -= twoPi;
    while (yaw < -Mathf::PI)
        yaw += twoPi;
}

void ThirdPersonCamera::ComputeEye()
{
    eye_ = smoothedTarget_ - GetLookDirection() * distance;
    if (eye_.z < minEyeZ)
        eye_.z = minEyeZ;
}

} // namespace Aurora
