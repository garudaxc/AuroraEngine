#pragma once

#include "Math/Vector.h"
#include "Math/Matrix.h"
#include "Math/MathFunction.h"

namespace Aurora
{

class ThirdPersonCamera
{
public:
    float yaw = -Mathf::HALF_PI;
    float pitch = 0.28f;
    float minPitch = -0.25f;
    float maxPitch = 1.25f;

    float distance = 4.4f;
    float targetDistance = 4.4f;
    float minDistance = 1.8f;
    float maxDistance = 12.0f;

    float fovRadians = Mathf::PI / 3.0f;
    float nearPlane = 0.1f;
    float farPlane = 500.0f;
    float minEyeZ = 0.25f;

    float followSmoothRate = 14.0f;
    float zoomSmoothRate = 14.0f;

    void Reset(const Vector3f& target);
    void AddLookDelta(float deltaYaw, float deltaPitch);
    void AddZoomDelta(float wheelSteps);
    void Update(const Vector3f& desiredTarget, float dt);

    Vector3f GetForwardXY() const;
    Vector3f GetRightXY() const;
    Vector3f GetLookDirection() const;
    Vector3f GetEye() const { return eye_; }
    const Vector3f& GetTarget() const { return smoothedTarget_; }

    Matrix4f GetViewMatrix() const;
    Matrix4f GetProjectionMatrix(float aspect) const;
    Matrix4f GetClipToSkyMatrix(float aspect) const;

private:
    void ClampAngles();
    void ComputeEye();

    Vector3f smoothedTarget_{0.0f, 0.0f, 1.3f};
    Vector3f eye_{0.0f, 4.2f, 2.5f};
    bool initialized_ = false;
};

} // namespace Aurora
