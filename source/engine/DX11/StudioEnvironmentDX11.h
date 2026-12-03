#pragma once

#include "DX11/ShaderProgramDX11.h"
#include "Render/DiffuseSphericalHarmonics.h"
#include "Resource/Texture.h"

namespace Aurora
{

class StudioEnvironmentDX11
{
public:
    bool Create(std::string& error);
    void Reset();
    Texture* Radiance() const { return radiance_.get(); }
    bool BindLighting(const ShaderProgramDX11& program, ShaderProgramDX11::Parameters& view,
        ShaderProgramDX11::Parameters& material, std::string& error) const;

    static constexpr SamplerDesc Sampler{TextureFilter::Linear, TextureAddress::Clamp,
        TextureAddress::Clamp, TextureAddress::Clamp};

private:
    std::unique_ptr<Texture> radiance_;
    DiffuseShProjection::Coefficients diffuseCoefficients_;
};

} // namespace Aurora
