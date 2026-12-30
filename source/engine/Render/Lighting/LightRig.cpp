#include "Core/stdheader.h"
#include "Render/Lighting/LightRig.h"
#include "Math/Vector.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace Aurora
{
namespace
{

Vector3f SafeUnit(const Vector3f& v)
{
    const float lenSq = v.LengthSQ();
    if (lenSq > 1e-10f && std::isfinite(lenSq))
        return v * (1.0f / std::sqrt(lenSq));
    return {0.0f, -0.7f, 0.7f};
}

} // namespace

Vector4f AnalyticLight::BoundingSphere() const
{
    if (type != LightType::Box) return {position.x, position.y, position.z, range};
    const auto center = position - directionToLight * (range * 0.5f);
    const float radius = 0.5f * std::sqrt(boxWidth * boxWidth + boxHeight * boxHeight + range * range);
    return {center.x, center.y, center.z, radius};
}

Vector4f AnalyticLight::ShapeAndMask() const
{
    return {type == LightType::Box ? boxWidth * 0.5f : innerCos,
        type == LightType::Box ? boxHeight * 0.5f : outerCos,
        (std::max)(0.01f, range), float(lightMask & 0xffff)};
}

void LightRig::SetLight(size_t index, const AnalyticLight& light)
{
    if (index >= MaxLights)
        return;
    lights_[index] = light;
    lights_[index].directionToLight = SafeUnit(light.directionToLight);
    if (index + 1 > count_)
        count_ = index + 1;
}

void LightRig::SetCount(size_t count)
{
    count_ = (std::min)(count, MaxLights);
}

LightRig LightRig::MakePortraitPreset(PortraitLightPreset preset)
{
    LightRig rig;
    switch (preset)
    {
    case PortraitLightPreset::Rembrandt:
    {
        // Classic 45-degree warm key, cool soft fill, crisp rim backlight, gentle hair kicker.
        AnalyticLight key;
        key.type = LightType::Directional;
        key.directionToLight = SafeUnit({0.58f, -0.68f, 0.45f});
        key.color = {1.0f, 0.90f, 0.79f};
        key.intensity = 3.2f;
        key.radius = 0.22f;
        rig.SetLight(0, key);

        AnalyticLight fill;
        fill.type = LightType::Directional;
        fill.directionToLight = SafeUnit({-0.75f, -0.62f, 0.22f});
        fill.color = {0.72f, 0.84f, 1.0f};
        fill.intensity = 0.85f;
        fill.radius = 0.45f;
        rig.SetLight(1, fill);

        AnalyticLight rim;
        rim.type = LightType::Directional;
        rim.directionToLight = SafeUnit({-0.55f, 0.74f, 0.38f});
        rim.color = {0.95f, 0.86f, 0.78f};
        rim.intensity = 2.1f;
        rim.radius = 0.16f;
        rig.SetLight(2, rim);

        AnalyticLight kicker;
        kicker.type = LightType::Directional;
        kicker.directionToLight = SafeUnit({0.42f, 0.65f, 0.64f});
        kicker.color = {0.78f, 0.88f, 1.0f};
        kicker.intensity = 1.05f;
        kicker.radius = 0.28f;
        rig.SetLight(3, kicker);
        break;
    }
    case PortraitLightPreset::SoftBeauty:
    {
        // High-key centered beauty dish + wide fill + twin hair separation rims.
        AnalyticLight key;
        key.type = LightType::Directional;
        key.directionToLight = SafeUnit({0.14f, -0.88f, 0.46f});
        key.color = {1.0f, 0.96f, 0.93f};
        key.intensity = 2.6f;
        key.radius = 0.36f;
        rig.SetLight(0, key);

        AnalyticLight fill;
        fill.type = LightType::Directional;
        fill.directionToLight = SafeUnit({-0.45f, -0.82f, -0.35f});
        fill.color = {0.92f, 0.94f, 1.0f};
        fill.intensity = 1.2f;
        fill.radius = 0.55f;
        rig.SetLight(1, fill);

        AnalyticLight rimL;
        rimL.type = LightType::Directional;
        rimL.directionToLight = SafeUnit({-0.72f, 0.58f, 0.38f});
        rimL.color = {1.0f, 0.95f, 0.90f};
        rimL.intensity = 1.45f;
        rimL.radius = 0.25f;
        rig.SetLight(2, rimL);

        AnalyticLight rimR;
        rimR.type = LightType::Directional;
        rimR.directionToLight = SafeUnit({0.72f, 0.58f, 0.38f});
        rimR.color = {0.88f, 0.93f, 1.0f};
        rimR.intensity = 1.3f;
        rimR.radius = 0.25f;
        rig.SetLight(3, rimR);
        break;
    }
    case PortraitLightPreset::DramaticRim:
    {
        // Moody backlit portrait to showcase ear SSS transmission and anisotropic hair halo.
        AnalyticLight key;
        key.type = LightType::Directional;
        key.directionToLight = SafeUnit({0.72f, -0.45f, 0.52f});
        key.color = {1.0f, 0.84f, 0.68f};
        key.intensity = 2.3f;
        key.radius = 0.14f;
        rig.SetLight(0, key);

        AnalyticLight fill;
        fill.type = LightType::Directional;
        fill.directionToLight = SafeUnit({-0.65f, -0.72f, 0.24f});
        fill.color = {0.42f, 0.58f, 0.92f};
        fill.intensity = 0.42f;
        fill.radius = 0.40f;
        rig.SetLight(1, fill);

        AnalyticLight rimStrong;
        rimStrong.type = LightType::Directional;
        rimStrong.directionToLight = SafeUnit({-0.68f, 0.68f, 0.28f});
        rimStrong.color = {1.0f, 0.78f, 0.58f};
        rimStrong.intensity = 4.2f;
        rimStrong.radius = 0.12f;
        rig.SetLight(2, rimStrong);

        AnalyticLight crown;
        crown.type = LightType::Directional;
        crown.directionToLight = SafeUnit({0.18f, 0.82f, 0.54f});
        crown.color = {0.72f, 0.86f, 1.0f};
        crown.intensity = 2.6f;
        crown.radius = 0.15f;
        rig.SetLight(3, crown);
        break;
    }
    case PortraitLightPreset::OutdoorDaylight:
    default:
    {
        AnalyticLight sun;
        sun.type = LightType::Directional;
        sun.directionToLight = SafeUnit({0.48f, -0.58f, 0.66f});
        sun.color = {1.0f, 0.95f, 0.86f};
        sun.intensity = 3.5f;
        sun.radius = 0.08f;
        rig.SetLight(0, sun);

        AnalyticLight skyBounce;
        skyBounce.type = LightType::Directional;
        skyBounce.directionToLight = SafeUnit({-0.35f, -0.55f, 0.76f});
        skyBounce.color = {0.62f, 0.78f, 1.0f};
        skyBounce.intensity = 0.95f;
        skyBounce.radius = 0.65f;
        rig.SetLight(1, skyBounce);

        AnalyticLight groundBounce;
        groundBounce.type = LightType::Directional;
        groundBounce.directionToLight = SafeUnit({0.0f, -0.65f, -0.76f});
        groundBounce.color = {0.65f, 0.58f, 0.50f};
        groundBounce.intensity = 0.45f;
        groundBounce.radius = 0.75f;
        rig.SetLight(2, groundBounce);

        AnalyticLight backEdge;
        backEdge.type = LightType::Directional;
        backEdge.directionToLight = SafeUnit({-0.55f, 0.78f, 0.28f});
        backEdge.color = {0.82f, 0.90f, 1.0f};
        backEdge.intensity = 0.9f;
        backEdge.radius = 0.35f;
        rig.SetLight(3, backEdge);
        break;
    }
    }
    return rig;
}

bool LightRig::Bind(const ShaderProgram& program, ShaderProgram::Parameters& view) const
{
    const auto lightCountParam = program.Find(ShaderScope::View, "PortraitLightCount");
    if (!lightCountParam)
        return true;

    bool ok = view.Set(lightCountParam, static_cast<float>(count_));
    for (size_t i = 0; i < MaxLights; ++i)
    {
        const AnalyticLight& l = lights_[i];
        const Vector3f dir = SafeUnit(l.directionToLight);
        const auto posType = program.Find(ShaderScope::View, "PortraitLightPosType" + std::to_string(i));
        const auto dirRad = program.Find(ShaderScope::View, "PortraitLightDirRadius" + std::to_string(i));
        const auto colInt = program.Find(ShaderScope::View, "PortraitLightColorInt" + std::to_string(i));
        const auto spotRange = program.Find(ShaderScope::View, "PortraitLightSpotRange" + std::to_string(i));
        if (posType)
            ok &= view.Set(posType, Vector4f(l.position.x, l.position.y, l.position.z, static_cast<float>(l.type)));
        if (dirRad)
            ok &= view.Set(dirRad, Vector4f(dir.x, dir.y, dir.z, (std::max)(0.01f, l.radius)));
        if (colInt)
            ok &= view.Set(colInt, Vector4f(l.color.x, l.color.y, l.color.z, i < count_ ? l.intensity : 0.0f));
        if (spotRange)
            ok &= view.Set(spotRange, l.ShapeAndMask());
        if (auto right = program.Find(ShaderScope::View, "PortraitLightRight" + std::to_string(i)))
            ok &= view.Set(right, Vector4f(l.right.x, l.right.y, l.right.z, 0.0f));
    }
    return ok;
}

} // namespace Aurora
