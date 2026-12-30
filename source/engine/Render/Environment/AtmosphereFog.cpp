#include "Core/stdheader.h"
#include "Render/Environment/AtmosphereFog.h"

namespace Aurora
{

void AtmosphereFogReceiver::Find(const ShaderProgram& program)
{
    color_ = program.Find(ShaderScope::View, "FogColor");
    density_ = program.Find(ShaderScope::View, "FogDensity");
    startDistance_ = program.Find(ShaderScope::View, "FogStartDistance");
    heightFalloff_ = program.Find(ShaderScope::View, "FogHeightFalloff");
    heightBase_ = program.Find(ShaderScope::View, "FogHeightBase");
    skyBlend_ = program.Find(ShaderScope::View, "FogSkyBlend");
}

bool AtmosphereFogReceiver::Apply(ShaderProgram::Parameters& view, const FogSettings& settings) const
{
    if (!density_)
        return true;

    const float effectiveDensity = settings.enabled ? (std::max)(0.0f, settings.density) : 0.0f;
    bool ok = true;
    if (color_) ok &= view.Set(color_, settings.color);
    ok &= view.Set(density_, effectiveDensity);
    if (startDistance_) ok &= view.Set(startDistance_, (std::max)(0.0f, settings.startDistance));
    if (heightFalloff_) ok &= view.Set(heightFalloff_, (std::max)(0.0f, settings.heightFalloff));
    if (heightBase_) ok &= view.Set(heightBase_, settings.heightBase);
    if (skyBlend_) ok &= view.Set(skyBlend_, std::clamp(settings.skyBlend, 0.0f, 1.0f));
    return ok;
}

} // namespace Aurora
