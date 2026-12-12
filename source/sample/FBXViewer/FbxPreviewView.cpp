#include "FbxPreviewView.h"

#include <cmath>

namespace FbxViewer
{
using namespace Aurora;
namespace
{
struct AxisView
{
    Vector3f back;
    Vector3f up;
    float azimuth;
    float elevation;
};

const AxisView AxisViews[] = {
    {{0, -1, 0}, {0, 0, 1}, -Mathf::HALF_PI, 0},
    {{0, 1, 0}, {0, 0, 1}, Mathf::HALF_PI, 0},
    {{0, 0, 1}, {0, 1, 0}, -Mathf::HALF_PI, Mathf::HALF_PI},
    {{0, 0, -1}, {0, -1, 0}, -Mathf::HALF_PI, -Mathf::HALF_PI},
    {{-1, 0, 0}, {0, 0, 1}, Mathf::PI, 0},
    {{1, 0, 0}, {0, 0, 1}, 0, 0},
};
} // namespace

PreviewCameraAxes PreviewOrbit::Axes() const
{
    if (axis)
    {
        const auto& preset = AxisViews[static_cast<size_t>(*axis)];
        return {preset.back, Vector3f::Cross(preset.up, preset.back), preset.up};
    }
    const float horizontal = std::abs(elevation) >= Mathf::HALF_PI ? 0.0f : std::cos(elevation);
    const Vector3f back(horizontal * std::cos(azimuth), horizontal * std::sin(azimuth), std::sin(elevation));
    const Vector3f right(-std::sin(azimuth), std::cos(azimuth), 0);
    return {back, right, Vector3f::Cross(back, right)};
}

Vector3f PreviewOrbit::Eye(float distance) const
{
    if (axis)
        return target + AxisViews[static_cast<size_t>(*axis)].back * distance;
    const float horizontal = std::abs(elevation) >= Mathf::HALF_PI ? 0.0f : distance * std::cos(elevation);
    return target + Vector3f(horizontal * std::cos(azimuth), horizontal * std::sin(azimuth),
        distance * std::sin(elevation));
}

float PreviewOrbit::Distance(float fov, float aspect) const
{
    const float halfFov = (std::min)(fov * 0.5f, std::atan(std::tan(fov * 0.5f) * aspect));
    return 1.1f * zoom / std::sin(halfFov);
}

void PreviewOrbit::Align(PreviewAxis view)
{
    axis = view;
    const auto& preset = AxisViews[static_cast<size_t>(view)];
    azimuth = preset.azimuth;
    elevation = preset.elevation;
    target = Vector3f::ZERO;
}

void PreviewOrbit::Fit()
{
    target = Vector3f::ZERO;
    zoom = 1.0f;
}

void PreviewOrbit::ZoomBy(float wheelSteps)
{
    zoom = std::clamp(zoom * std::exp(-0.14f * wheelSteps), 0.2f, 20.0f);
}

void ApplyPreviewDrag(PreviewDrag drag, float dx, float dy, float dpiScale, float fov, float width, float height,
    PreviewOrbit& orbit, Quaternionf& modelRotation, std::array<float, 3>& lightDirection)
{
    if ((dx == 0.0f && dy == 0.0f) || width <= 0 || height <= 0)
        return;

    const float sensitivity = 0.008f / dpiScale;
    if (drag == PreviewDrag::Camera)
    {
        orbit.axis.reset();
        orbit.azimuth = std::remainder(orbit.azimuth - dx * sensitivity, 2.0f * Mathf::PI);
        orbit.elevation = std::clamp(orbit.elevation + dy * sensitivity, -Mathf::HALF_PI, Mathf::HALF_PI);
        return;
    }

    const auto axes = orbit.Axes();
    if (drag == PreviewDrag::Pan)
    {
        const float unitsPerPixel = 2.0f * orbit.Distance(fov, width / height) * std::tan(fov * 0.5f) / height;
        orbit.target += (axes.up * dy - axes.right * dx) * unitsPerPixel;
        return;
    }

    const Quaternionf horizontal(axes.up, dx * sensitivity);
    const Quaternionf vertical(axes.right, dy * sensitivity);
    Quaternionf rotation;
    QuaternionMultiply(rotation, vertical, horizontal);
    if (drag == PreviewDrag::Light)
    {
        Vector3f direction;
        Vector3Rotate(direction, Vector3f(lightDirection.data()), rotation);
        lightDirection = {direction.x, direction.y, direction.z};
        return;
    }

    Quaternionf combined;
    QuaternionMultiply(combined, rotation, modelRotation);
    combined.Normalize();
    modelRotation = combined;
}

Matrix4f PreviewModelMatrix(const Quaternionf& rotation)
{
    Matrix4f matrix;
    return MatrixFromQuaternion(matrix, rotation);
}

AABB TransformPreviewBounds(const AABB& bounds, const Matrix4f& world)
{
    AABB result;
    if (bounds.vMin.x > bounds.vMax.x || bounds.vMin.y > bounds.vMax.y || bounds.vMin.z > bounds.vMax.z)
        return result;
    for (unsigned corner = 0; corner < 8; ++corner)
    {
        const Vector3f point(corner & 1 ? bounds.vMax.x : bounds.vMin.x,
            corner & 2 ? bounds.vMax.y : bounds.vMin.y,
            corner & 4 ? bounds.vMax.z : bounds.vMin.z);
        result.Merge(point * world);
    }
    return result;
}

Vector2f PreviewClipPlanes(const AABB& bounds, const Matrix4f& view, float distance)
{
    constexpr float minNear = 0.005f;
    constexpr float padding = 0.05f;
    const auto center = bounds.vMin * 0.5f + bounds.vMax * 0.5f;
    const auto extent = bounds.vMax * 0.5f - bounds.vMin * 0.5f;
    const float depth = -(center * view).z;
    const float halfDepth = extent.x * std::abs(view._13) + extent.y * std::abs(view._23) +
        extent.z * std::abs(view._33);
    return {(std::max)(minNear, (std::min)(distance - 1.2f, depth - halfDepth - padding)),
        (std::max)(distance + 1.2f, depth + halfDepth + padding)};
}

} // namespace FbxViewer
