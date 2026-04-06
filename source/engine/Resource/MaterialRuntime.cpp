#include "Resource/Material.h"

#include "Core/Log.h"
#include "Resource/MaterialInstance.h"

namespace Aurora
{

namespace
{

static bool IsVectorTypeMatch(ShaderValueType t, int n)
{
    if (n == 1)
    {
        return t == ShaderValueType::Float;
    }
    if (n == 2)
    {
        return t == ShaderValueType::Float2;
    }
    if (n == 3)
    {
        return t == ShaderValueType::Float3;
    }
    return t == ShaderValueType::Float4;
}

}  // namespace

Material::Material(const ShaderEffectPtr& effect)
    : effect_(effect)
{
}

shared_ptr<MaterialInstance> Material::CreateInstance() const
{
    return make_shared<MaterialInstance>(shared_ptr<const Material>(shared_from_this()));
}

bool Material::SetValueInternal(const String& name, const ShaderValue& value)
{
    if (effect_ == nullptr)
    {
        return false;
    }
    if (!effect_->HasParameter(name, value.type))
    {
        if (GLog != nullptr)
        {
            GLog->Warning("Material::SetValueInternal: parameter \"%s\" missing on effect \"%s\"",
                          name.c_str(),
                          effect_->GetName().c_str());
        }
        return false;
    }
    defaultValues_[name] = value;
    return true;
}

bool Material::SetFloat(const String& name, float v)
{
    ShaderValue val;
    val.type = ShaderValueType::Float;
    val.vec.x = v;
    return SetValueInternal(name, val);
}

bool Material::SetFloat2(const String& name, const Vector2f& v)
{
    ShaderValue val;
    val.type = ShaderValueType::Float2;
    val.vec = Vector4f(v.x, v.y, 0.f, 0.f);
    return SetValueInternal(name, val);
}

bool Material::SetFloat3(const String& name, const Vector3f& v)
{
    ShaderValue val;
    val.type = ShaderValueType::Float3;
    val.vec = Vector4f(v.x, v.y, v.z, 0.f);
    return SetValueInternal(name, val);
}

bool Material::SetFloat4(const String& name, const Vector4f& v)
{
    ShaderValue val;
    val.type = ShaderValueType::Float4;
    val.vec = v;
    return SetValueInternal(name, val);
}

bool Material::SetMatrix(const String& name, const Matrix4f& v)
{
    ShaderValue val;
    val.type = ShaderValueType::Matrix4x4;
    val.mat = v;
    return SetValueInternal(name, val);
}

bool Material::SetTexture(const String& name, Texture* tex)
{
    ShaderValue val;
    val.type = ShaderValueType::Texture2D;
    val.tex = tex;
    return SetValueInternal(name, val);
}

bool Material::HasOverride(const String& name) const
{
    (void)name;
    return false;
}

shared_ptr<const Material> Material::GetParentMaterial() const
{
    return shared_ptr<const Material>();
}

bool Material::TryGetResolvedValue(const String& name, ShaderValue& outValue) const
{
    const auto it = defaultValues_.find(name);
    if (it == defaultValues_.end())
    {
        return false;
    }
    outValue = it->second;
    return true;
}

void Material::Bind() const
{
    if (effect_ == nullptr)
    {
        return;
    }

    effect_->BindProgram();
    for (const auto& kv : defaultValues_)
    {
        effect_->ApplyParameter(kv.first, kv.second);
    }
}

MaterialInstance::MaterialInstance(const shared_ptr<const Material>& parentMaterial)
    : MaterialInstance(nullptr, vector<ShaderVariableValue*>())
{
    parentMaterial_ = parentMaterial;
}

bool MaterialInstance::SetFloat(const String& name, float v)
{
    ShaderValue val;
    val.type = ShaderValueType::Float;
    val.vec = Vector4f(v, 0.f, 0.f, 0.f);
    overrideValues_[name] = val;
    return true;
}

bool MaterialInstance::SetFloat2(const String& name, const Vector2f& v)
{
    ShaderValue val;
    val.type = ShaderValueType::Float2;
    val.vec = Vector4f(v.x, v.y, 0.f, 0.f);
    overrideValues_[name] = val;
    return true;
}

bool MaterialInstance::SetFloat3(const String& name, const Vector3f& v)
{
    ShaderValue val;
    val.type = ShaderValueType::Float3;
    val.vec = Vector4f(v.x, v.y, v.z, 0.f);
    overrideValues_[name] = val;
    return true;
}

bool MaterialInstance::SetFloat4(const String& name, const Vector4f& v)
{
    ShaderValue val;
    val.type = ShaderValueType::Float4;
    val.vec = v;
    overrideValues_[name] = val;
    return true;
}

bool MaterialInstance::SetMatrix(const String& name, const Matrix4f& v)
{
    ShaderValue val;
    val.type = ShaderValueType::Matrix4x4;
    val.mat = v;
    overrideValues_[name] = val;
    return true;
}

bool MaterialInstance::SetTexture(const String& name, Texture* tex)
{
    ShaderValue val;
    val.type = ShaderValueType::Texture2D;
    val.tex = tex;
    overrideValues_[name] = val;
    return true;
}

bool MaterialInstance::HasOverride(const String& name) const
{
    return overrideValues_.find(name) != overrideValues_.end();
}

shared_ptr<const Material> MaterialInstance::GetParentMaterial() const
{
    return parentMaterial_;
}

ShaderEffectPtr MaterialInstance::GetEffect() const
{
    return parentMaterial_ != nullptr ? parentMaterial_->GetEffect() : nullptr;
}

bool MaterialInstance::TryGetResolvedValue(const String& name, ShaderValue& outValue) const
{
    const auto it = overrideValues_.find(name);
    if (it != overrideValues_.end())
    {
        outValue = it->second;
        return true;
    }

    if (parentMaterial_ != nullptr)
    {
        return parentMaterial_->TryGetResolvedValue(name, outValue);
    }
    return false;
}

void MaterialInstance::Bind() const
{
    const auto effect = GetEffect();
    if (effect == nullptr)
    {
        return;
    }

    effect->BindProgram();
    if (parentMaterial_ != nullptr)
    {
        ShaderValue v;
        // Parent defaults first.
        // There is no public default iteration API by design; bind parent then re-apply overrides.
        parentMaterial_->Bind();
    }

    for (const auto& kv : overrideValues_)
    {
        effect->ApplyParameter(kv.first, kv.second);
    }
}

void MaterialInstance::ClearOverride(const String& name)
{
    overrideValues_.erase(name);
}

void MaterialInstance::ClearAllOverrides()
{
    overrideValues_.clear();
}

}  // namespace Aurora
