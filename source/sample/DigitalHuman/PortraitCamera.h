#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Scene/AABB.h"

namespace DigitalHuman
{

enum class CameraPreset
{
    Bust = 0,
    Front,
    BacklitEar,
    EyeMacro,
    HairHighlight,
};

class PortraitCamera
{
public:
    void ConfigureFromBounds(const Aurora::AABB& bounds);
    void ApplyPreset(CameraPreset preset, bool snap = false);
    void Orbit(float deltaYaw, float deltaPitch);
    void Zoom(float steps);
    void Pan(float deltaX, float deltaY);
    void Update(float dt);

    void SetFocalLengthMm(float mm);
    float FocalLengthMm() const { return focalLengthMm_; }
    float VerticalFovRadians() const;

    Aurora::Vector3f EyePosition() const { return eye_; }
    Aurora::Vector3f TargetPosition() const { return target_; }
    Aurora::Matrix4f ViewMatrix() const;
    Aurora::Matrix4f ProjectionMatrix(float aspect) const;
    Aurora::Matrix4f ClipToSkyMatrix(float aspect) const;

private:
    void RecomputeEye();

    float focalLengthMm_ = 65.0f;
    float yaw_ = -1.25f;
    float pitch_ = 0.06f;
    float distance_ = 0.56f;
    Aurora::Vector3f target_{0.0f, -0.02f, 0.01f};

    float goalYaw_ = -1.25f;
    float goalPitch_ = 0.06f;
    float goalDistance_ = 0.56f;
    Aurora::Vector3f goalTarget_{0.0f, -0.02f, 0.01f};

    Aurora::Vector3f eye_{0.0f, -0.55f, 0.05f};
    Aurora::Vector3f modelCenter_{0.0f, 0.0f, 0.0f};
    float modelHeight_ = 0.36f;
};

} // namespace DigitalHuman
