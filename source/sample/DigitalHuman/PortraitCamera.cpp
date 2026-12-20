#include "PortraitCamera.h"
#include "Math/MathFunction.h"

#include <algorithm>
#include <cmath>

namespace DigitalHuman
{

void PortraitCamera::ConfigureFromBounds(const Aurora::AABB& bounds)
{
    modelCenter_ = (bounds.vMin + bounds.vMax) * 0.5f;
    const Aurora::Vector3f ext = bounds.vMax - bounds.vMin;
    modelHeight_ = (std::max)(0.10f, ext.z);
    ApplyPreset(CameraPreset::Bust, true);
}

void PortraitCamera::SetFocalLengthMm(float mm)
{
    focalLengthMm_ = std::clamp(mm, 24.0f, 135.0f);
}

float PortraitCamera::VerticalFovRadians() const
{
    // 35mm full-frame sensor height = 24 mm.
    return 2.0f * std::atan(12.0f / (std::max)(16.0f, focalLengthMm_));
}

void PortraitCamera::ApplyPreset(CameraPreset preset, bool snap)
{
    // Face looks along -Y in Aurora Z-up space.
    // Camera eye offset uses yaw=-PI/2 to sit directly in front at (0, -dist, 0).
    const float h = modelHeight_;
    switch (preset)
    {
    case CameraPreset::Bust:
        goalYaw_ = -Aurora::Mathf::HALF_PI + 0.36f;
        goalPitch_ = 0.05f;
        goalDistance_ = h * 2.38f;
        goalTarget_ = modelCenter_ + Aurora::Vector3f(0.0f, 0.0f, h * 0.06f);
        break;
    case CameraPreset::Front:
        goalYaw_ = -Aurora::Mathf::HALF_PI;
        goalPitch_ = 0.02f;
        goalDistance_ = h * 1.95f;
        goalTarget_ = modelCenter_ + Aurora::Vector3f(0.0f, -0.02f, h * 0.12f);
        break;
    case CameraPreset::BacklitEar:
        goalYaw_ = -0.22f; // Looking from right-front side toward the ear with rim light behind it.
        goalPitch_ = 0.04f;
        goalDistance_ = h * 1.45f;
        goalTarget_ = modelCenter_ + Aurora::Vector3f(h * 0.20f, 0.01f, h * 0.12f);
        break;
    case CameraPreset::EyeMacro:
        goalYaw_ = -Aurora::Mathf::HALF_PI + 0.12f;
        goalPitch_ = 0.02f;
        goalDistance_ = h * 0.58f;
        goalTarget_ = modelCenter_ + Aurora::Vector3f(h * 0.085f, -h * 0.22f, h * 0.21f);
        break;
    case CameraPreset::HairHighlight:
        goalYaw_ = -Aurora::Mathf::HALF_PI + 1.05f;
        goalPitch_ = 0.34f;
        goalDistance_ = h * 1.92f;
        goalTarget_ = modelCenter_ + Aurora::Vector3f(0.0f, 0.02f, h * 0.16f);
        break;
    }

    if (snap)
    {
        yaw_ = goalYaw_;
        pitch_ = goalPitch_;
        distance_ = goalDistance_;
        target_ = goalTarget_;
    }
    RecomputeEye();
}

void PortraitCamera::Orbit(float deltaYaw, float deltaPitch)
{
    goalYaw_ += deltaYaw;
    goalPitch_ = std::clamp(goalPitch_ + deltaPitch, -1.15f, 1.35f);
    yaw_ = goalYaw_;
    pitch_ = goalPitch_;
    RecomputeEye();
}

void PortraitCamera::Zoom(float steps)
{
    goalDistance_ = std::clamp(goalDistance_ * std::exp(-steps * 0.12f), modelHeight_ * 0.25f, modelHeight_ * 6.0f);
    distance_ = goalDistance_;
    RecomputeEye();
}

void PortraitCamera::Pan(float deltaX, float deltaY)
{
    Aurora::Vector3f forward = target_ - eye_;
    forward.Normalize();
    Aurora::Vector3f right = forward.Cross(Aurora::Vector3f::UNIT_Z);
    if (right.LengthSQ() > 1e-6f)
        right.Normalize();
    Aurora::Vector3f up = right.Cross(forward);
    up.Normalize();
    const float scale = distance_ * 0.0016f;
    goalTarget_ += right * (-deltaX * scale) + up * (deltaY * scale);
    target_ = goalTarget_;
    RecomputeEye();
}

void PortraitCamera::Update(float dt)
{
    if (dt <= 0.0f)
    {
        RecomputeEye();
        return;
    }
    const float alpha = 1.0f - std::exp(-8.0f * dt);
    yaw_ += (goalYaw_ - yaw_) * alpha;
    pitch_ += (goalPitch_ - pitch_) * alpha;
    distance_ += (goalDistance_ - distance_) * alpha;
    target_ += (goalTarget_ - target_) * alpha;
    RecomputeEye();
}

void PortraitCamera::RecomputeEye()
{
    const float cp = std::cos(pitch_);
    const float sp = std::sin(pitch_);
    const Aurora::Vector3f offset(cp * std::cos(yaw_), cp * std::sin(yaw_), sp);
    eye_ = target_ + offset * distance_;
}

Aurora::Matrix4f PortraitCamera::ViewMatrix() const
{
    return Aurora::Matrix4f::LookAtRH(eye_, target_, Aurora::Vector3f::UNIT_Z);
}

Aurora::Matrix4f PortraitCamera::ProjectionMatrix(float aspect) const
{
    return Aurora::Matrix4f::PerspectiveFovRH(VerticalFovRadians(), (std::max)(0.1f, aspect), 0.01f, 30.0f);
}

Aurora::Matrix4f PortraitCamera::ClipToSkyMatrix(float aspect) const
{
    const Aurora::Matrix4f view = ViewMatrix();
    const Aurora::Matrix4f proj = ProjectionMatrix(aspect);
    return Aurora::Matrix4f(
        view._11 / proj._11, view._21 / proj._11, view._31 / proj._11, 0.0f,
        view._12 / proj._22, view._22 / proj._22, view._32 / proj._22, 0.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        -view._13, -view._23, -view._33, 1.0f);
}

} // namespace DigitalHuman
