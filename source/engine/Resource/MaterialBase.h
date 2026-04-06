#pragma once

#include "Core/stdheader.h"
#include "Shader/ShaderEffect.h"

namespace Aurora
{

class Material;

class MaterialBase
{
public:
    virtual ~MaterialBase() = default;

    virtual bool SetFloat(const String& name, float v) = 0;
    virtual bool SetFloat2(const String& name, const Vector2f& v) = 0;
    virtual bool SetFloat3(const String& name, const Vector3f& v) = 0;
    virtual bool SetFloat4(const String& name, const Vector4f& v) = 0;
    virtual bool SetMatrix(const String& name, const Matrix4f& v) = 0;
    virtual bool SetTexture(const String& name, Texture* tex) = 0;

    virtual bool IsInstance() const = 0;
    virtual bool HasOverride(const String& name) const = 0;
    virtual shared_ptr<const Material> GetParentMaterial() const = 0;

    virtual ShaderEffectPtr GetEffect() const = 0;
    virtual bool TryGetResolvedValue(const String& name, ShaderValue& outValue) const = 0;

    virtual void Bind() const = 0;
};

}  // namespace Aurora
