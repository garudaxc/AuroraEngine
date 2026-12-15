#pragma once

#include "Shader/ShaderProgram.h"
#include "Render/DiffuseSphericalHarmonics.h"
#include "Resource/Texture.h"

namespace Aurora
{

enum class EnvironmentPreset
{
    Studio = 0,
    OutdoorDay,
};

struct EnvironmentSettings
{
    Vector3f zenithColor{0.072f, 0.083f, 0.105f};
    Vector3f horizonColor{0.045f, 0.052f, 0.066f};
    Vector3f groundColor{0.022f, 0.025f, 0.032f};
    Vector3f sunDirection{0.5f, -0.7f, 1.0f};
    Vector3f sunRadiance{4.8f, 4.1f, 3.3f};
    float sunFalloff = 22.0f;
    float horizonGlow = 0.0f;
    bool studioLights = true;
};

EnvironmentSettings MakeEnvironmentPreset(EnvironmentPreset preset);

class StudioEnvironment
{
public:
    bool Create(std::string& error);
    bool Create(EnvironmentPreset preset, std::string& error);
    bool Create(const EnvironmentSettings& settings, std::string& error);
    void Reset();
    Texture* Radiance() const { return radiance_.get(); }
    bool BindLighting(const ShaderProgram& program, ShaderProgram::Parameters& view,
        ShaderProgram::Parameters& material, std::string& error) const;

    static constexpr SamplerDesc Sampler{TextureFilter::Linear, TextureAddress::Clamp,
        TextureAddress::Clamp, TextureAddress::Clamp};

private:
    std::unique_ptr<Texture> radiance_;
    DiffuseShProjection::Coefficients diffuseCoefficients_;
};

} // namespace Aurora
