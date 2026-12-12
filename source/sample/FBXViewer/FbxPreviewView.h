#pragma once

#include "Scene/AABB.h"

#include <array>
#include <optional>

namespace FbxViewer
{

enum class PreviewAxis { Front, Back, Top, Bottom, Left, Right };
enum class PreviewDrag { Model, Camera, Light, Pan };

struct PreviewCameraAxes
{
    Aurora::Vector3f back;
    Aurora::Vector3f right;
    Aurora::Vector3f up;
};

struct PreviewOrbit
{
    float azimuth = -0.9f;
    float elevation = 0.55f;
    float zoom = 1.0f;
    Aurora::Vector3f target = Aurora::Vector3f::ZERO;
    std::optional<PreviewAxis> axis;

    PreviewCameraAxes Axes() const;
    Aurora::Vector3f Eye(float distance) const;
    float Distance(float fov, float aspect) const;
    void Align(PreviewAxis view);
    void Fit();
    void ZoomBy(float wheelSteps);
};

void ApplyPreviewDrag(PreviewDrag drag, float dx, float dy, float dpiScale, float fov, float width, float height,
    PreviewOrbit& orbit, Aurora::Quaternionf& modelRotation, std::array<float, 3>& lightDirection);

Aurora::Matrix4f PreviewModelMatrix(const Aurora::Quaternionf& rotation);
Aurora::AABB TransformPreviewBounds(const Aurora::AABB& bounds, const Aurora::Matrix4f& world);
Aurora::Vector2f PreviewClipPlanes(const Aurora::AABB& worldBounds, const Aurora::Matrix4f& view, float distance);

} // namespace FbxViewer
