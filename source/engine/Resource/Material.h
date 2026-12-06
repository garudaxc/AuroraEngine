#pragma once

#include "Core/stdheader.h"
#include "Resource/MaterialBase.h"

namespace Aurora
{

class MaterialInstance;

class Material : public MaterialBase, public enable_shared_from_this<Material>
{
public:
    explicit Material(const ShaderEffectPtr& effect);
    ~Material() override = default;

    shared_ptr<MaterialInstance> CreateInstance() const;

    bool SetFloat(const String& name, float v) override;
    bool SetFloat2(const String& name, const Vector2f& v) override;
    bool SetFloat3(const String& name, const Vector3f& v) override;
    bool SetFloat4(const String& name, const Vector4f& v) override;
    bool SetMatrix(const String& name, const Matrix4f& v) override;
    bool SetTexture(const String& name, Texture* tex) override;

    bool IsInstance() const override { return false; }
    bool HasOverride(const String& name) const override;
    shared_ptr<const Material> GetParentMaterial() const override;

    ShaderEffectPtr GetEffect() const override { return effect_; }
    bool TryGetResolvedValue(const String& name, ShaderValue& outValue) const override;
    void Bind() const override;

private:
    bool SetValueInternal(const String& name, const ShaderValue& value);

    ShaderEffectPtr effect_;
    map<String, ShaderValue> defaultValues_;
};

} // namespace Aurora
