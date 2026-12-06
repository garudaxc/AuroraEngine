#pragma once

#include "Shader/ShaderProgram.h"
#include "Render/DiffuseSphericalHarmonics.h"
#include "Resource/Texture.h"

namespace Aurora
{

class StudioEnvironment
{
public:
    bool Create(std::string& error);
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
