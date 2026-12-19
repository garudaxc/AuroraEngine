#include "Core/stdheader.h"
#include "Render/ShadowRender.h"

#include <cmath>

namespace Aurora
{
namespace
{
bool IsFinite(const Vector3f& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
} // namespace

bool FitDirectionalShadow(const AABB& sceneBounds, const Vector3f& directionToLight,
    unsigned mapSize, Matrix4f& worldToClip, bool snapToTexels, float* outTexelWorldSize)
{
    constexpr float minimumExtent = 0.001f;
    constexpr unsigned borderTexels = 2;
    const auto& min = sceneBounds.vMin;
    const auto& max = sceneBounds.vMax;
    if (mapSize <= 2 * borderTexels || !IsFinite(min) || !IsFinite(max) ||
        min.x > max.x || min.y > max.y || min.z > max.z || !IsFinite(directionToLight))
        return false;

    const double length = std::hypot(double(directionToLight.x), double(directionToLight.y),
        double(directionToLight.z));
    if (length == 0)
        return false;

    const Vector3f light(float(directionToLight.x / length), float(directionToLight.y / length),
        float(directionToLight.z / length));
    const auto& up = std::abs(light.z) < 0.99f ? Vector3f::UNIT_Z : Vector3f::UNIT_Y;
    const auto localView = Matrix4f::LookAtRH(light, Vector3f::ZERO, up);
    const auto center = min * 0.5f + max * 0.5f;
    std::vector<Vector3f> corners;
    sceneBounds.GetVertexPos(corners);
    AABB fitted;
    for (const auto& corner : corners)
        fitted.Merge((corner - center) * localView);

    const auto extent = fitted.vMax - fitted.vMin;
    const auto middle = fitted.vMin * 0.5f + fitted.vMax * 0.5f;
    const bool doSnap = snapToTexels && mapSize > 2 * borderTexels + 1;
    const float xyScale = doSnap
        ? float(mapSize) / float(mapSize - 2 * borderTexels - 1)
        : float(mapSize) / float(mapSize - 2 * borderTexels);
    const float halfX = 0.5f * (std::max)(extent.x, minimumExtent) * xyScale;
    const float halfY = 0.5f * (std::max)(extent.y, minimumExtent) * xyScale;
    const float texelX = (2.0f * halfX) / float(mapSize);
    const float texelY = (2.0f * halfY) / float(mapSize);
    Vector3f snappedMiddle = middle;
    if (doSnap)
    {
        const Vector3f originInLight = Vector3f::ZERO * localView;
        const Vector3f centerRot = center * localView - originInLight;
        const float worldMidX = centerRot.x + middle.x;
        const float worldMidY = centerRot.y + middle.y;
        snappedMiddle.x = std::floor(worldMidX / texelX + 0.5f) * texelX - centerRot.x;
        snappedMiddle.y = std::floor(worldMidY / texelY + 0.5f) * texelY - centerRot.y;
    }
    const float depthPad = (std::max)(minimumExtent, extent.z * 0.01f);
    auto view = Matrix4f::Translate(-center) * localView;
    view *= Matrix4f::Translate(Vector3f(0, 0, -fitted.vMax.z - 2 * depthPad));
    const auto projection = Matrix4f::OrthoOffCenterRH(snappedMiddle.x - halfX, snappedMiddle.x + halfX,
        snappedMiddle.y - halfY, snappedMiddle.y + halfY, depthPad, extent.z + 3 * depthPad);
    const auto fittedMatrix = view * projection;
    if (!std::all_of(std::begin(fittedMatrix.m), std::end(fittedMatrix.m),
        [](float value) { return std::isfinite(value); }))
        return false;

    worldToClip = fittedMatrix;
    if (outTexelWorldSize)
        *outTexelWorldSize = (std::max)(texelX, texelY);
    return true;
}

} // namespace Aurora
