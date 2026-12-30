#pragma once

#include "Math/Vector.h"
#include "Shader/ShaderProgram.h"

namespace Aurora
{

struct FogSettings
{
    Vector3f color{0.68f, 0.78f, 0.90f};
    float density = 0.0085f;
    float startDistance = 12.0f;
    float heightFalloff = 0.04f;
    float heightBase = 0.0f;
    float skyBlend = 1.0f;
    bool enabled = true;
};

class AtmosphereFogReceiver
{
public:
    void Find(const ShaderProgram& program);
    explicit operator bool() const { return static_cast<bool>(density_); }
    bool Apply(ShaderProgram::Parameters& view, const FogSettings& settings) const;

private:
    ShaderProgram::Parameter color_;
    ShaderProgram::Parameter density_;
    ShaderProgram::Parameter startDistance_;
    ShaderProgram::Parameter heightFalloff_;
    ShaderProgram::Parameter heightBase_;
    ShaderProgram::Parameter skyBlend_;
};

} // namespace Aurora
