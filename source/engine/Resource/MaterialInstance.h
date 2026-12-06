#pragma once

#include "Core/stdheader.h"
#include "Resource/MaterialBase.h"

namespace Aurora
{

class Material;
class Texture;

class MaterialInstance : public MaterialBase
{
public:
    explicit MaterialInstance(const shared_ptr<const Material>& parentMaterial);
    ~MaterialInstance() override = default;

    bool SetFloat(const String& name, float v) override;
    bool SetFloat2(const String& name, const Vector2f& v) override;
    bool SetFloat3(const String& name, const Vector3f& v) override;
    bool SetFloat4(const String& name, const Vector4f& v) override;
    bool SetMatrix(const String& name, const Matrix4f& v) override;
    bool SetTexture(const String& name, Texture* tex) override;

    bool IsInstance() const override { return true; }
    bool HasOverride(const String& name) const override;
    shared_ptr<const Material> GetParentMaterial() const override;

    ShaderEffectPtr GetEffect() const override;
    bool TryGetResolvedValue(const String& name, ShaderValue& outValue) const override;
    void Bind() const override;

    void ClearOverride(const String& name);
    void ClearAllOverrides();

private:
    shared_ptr<const Material> parentMaterial_;
    map<String, ShaderValue> overrideValues_;
};

} // namespace Aurora
