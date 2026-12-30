#include "Core/stdheader.h"
#include "Render/Lighting/ShadowRender.h"
#include "Render/Pipeline/SceneRenderExtractor.h"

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


bool FitShadowCascades(const ExtractedCamera& camera, const Vector3f& directionToLight,
    float distance, unsigned count, unsigned tileSize, ShadowCascadeSet& out)
{
    out = {};
    const float nearZ = camera.nearPlane;
    const float farZ = (std::min)(camera.farPlane, distance);
    const auto& p = camera.proj;
    if ((count != 2 && count != 4) || tileSize < 16 || !(nearZ > 0 && farZ > nearZ) ||
        !std::isfinite(farZ) || !std::isfinite(distance) || !std::isfinite(camera.farPlane) ||
        !IsFinite(camera.eye) || !IsFinite(camera.forward) || !IsFinite(camera.right) || !IsFinite(camera.up) ||
        !IsFinite(directionToLight) || directionToLight.Dot(directionToLight) < 1e-10f ||
        !(std::abs(p._11) > 1e-6f && std::abs(p._22) > 1e-6f) ||
        !(std::abs(p._34) > 1e-6f || std::abs(p._44) > 1e-6f))
        return false;

    Vector3f light = directionToLight;
    light.Normalize();
    // Rotate +Z to the sun along the shortest arc. No azimuth singularity at zenith.
    const float k = 1.0f / (1.0f + (std::max)(light.z, -0.9999f));
    Vector3f axisX = light.z < -0.9999f ? Vector3f::Cross(Vector3f::UNIT_Y, light) :
        Vector3f(1.0f - light.x * light.x * k, -light.x * light.y * k, -light.x);
    axisX.Normalize();
    const auto axisY = Vector3f::Cross(light, axisX);
    out.viewDepth = Vector4f(camera.forward.x, camera.forward.y, camera.forward.z,
        -camera.eye.Dot(camera.forward));
    out.tileSize = tileSize;
    const auto split = [=](unsigned i) {
        const float u = float(i) / float(count);
        return i == count ? farZ : 0.25f * (nearZ + u * (farZ - nearZ)) +
            0.75f * nearZ * std::pow(farZ / nearZ, u);
    };
    // Bound the search volume even for unbounded terrain and extreme sun angles.
    const float casterReach = (std::max)(100.0f, farZ * 2.0f);
    for (unsigned i = 0; i < count; ++i)
    {
        auto& level = out.levels[i];
        level.start = split(i);
        level.end = split(i + 1);
        level.blendStart = level.end - (level.end - level.start) * 0.1f;
        const float sliceStart = i ? out.levels[i-1].blendStart : nearZ;
        // Invert the projection at a specified linear z. This also handles
        // off-centre frusta, without subtracting large world-space coordinates.
        std::array<Vector3f, 8> corners;
        Vector3f middle = Vector3f::ZERO;
        for (unsigned j = 0; j < corners.size(); ++j)
        {
            const float depth = j & 4u ? level.end : sliceStart;
            const float w = p._44 - depth * p._34;
            const float x = ((j & 1u ? w : -w) + depth * p._31 - p._41) / p._11;
            const float y = ((j & 2u ? w : -w) + depth * p._32 - p._42) / p._22;
            corners[j] = Vector3f(x, y, depth);
            middle += corners[j] * 0.125f;
        }
        float radius = 0.0f;
        for (const auto& c : corners)
            radius = (std::max)(radius, (c - middle).Length());
        if (!std::isfinite(radius) || radius < 1e-6f)
            return false;
        // Three PCF guard texels and one more for grid snapping.
        const float texel = 2.0f * radius / float(tileSize - 8);
        const float halfSize = texel * float(tileSize) * 0.5f;
        const auto center = camera.eye + camera.right * middle.x + camera.up * middle.y + camera.forward * middle.z;
        const float x0 = std::round(center.Dot(axisX) / texel) * texel;
        const float y0 = std::round(center.Dot(axisY) / texel) * texel;
        float lo = center.Dot(light) + radius, hi = center.Dot(light) - radius;
        for (const auto& c : corners)
        {
            const auto world = camera.eye + camera.right*c.x + camera.up*c.y + camera.forward*c.z;
            const float z = world.Dot(light);
            lo = (std::min)(lo, z);
            hi = (std::max)(hi, z);
        }
        const float pad = (std::max)(0.05f, 4.0f * texel);
        lo -= pad;
        hi += casterReach + pad;
        level.depthSpan = hi - lo;
        level.texelWorldSize = texel;
        const auto x = axisX / halfSize, y = axisY / halfSize, z = -light / level.depthSpan;
        level.worldToClip = Matrix4f(
            x.x, y.x, z.x, 0, x.y, y.y, z.y, 0, x.z, y.z, z.z, 0,
            -x0 / halfSize, -y0 / halfSize, hi / level.depthSpan, 1);
        for (float value : level.worldToClip.m)
            if (!std::isfinite(value)) return false;
        for (unsigned j = 0; j < 8; ++j)
            level.casterBounds.Merge(axisX * (x0 + (j&1u ? halfSize : -halfSize)) +
                axisY * (y0 + (j&2u ? halfSize : -halfSize)) + light * (j&4u ? hi : lo));
        out.casterBounds.Merge(level.casterBounds);
    }
    out.count = count;
    return true;
}

bool ShadowCascadeIntersects(const ShadowCascade& level, const AABB& bounds)
{
    if (!SceneSpatialIndex::IsValidBounds(bounds))
        return true;
    const auto c = (bounds.vMax + bounds.vMin) * 0.5f;
    const auto h = (bounds.vMax - bounds.vMin) * 0.5f;
    const auto& m = level.worldToClip;
    const auto clip = c * m;
    const auto extent = [&](float x, float y, float z) {
        return std::abs(x)*h.x + std::abs(y)*h.y + std::abs(z)*h.z;
    };
    const float dz = extent(m._13, m._23, m._33);
    return std::abs(clip.x) <= 1 + extent(m._11, m._21, m._31) &&
        std::abs(clip.y) <= 1 + extent(m._12, m._22, m._32) && clip.z >= -dz && clip.z <= 1 + dz;
}

} // namespace Aurora
