#pragma once

#include "Core/stdheader.h"
#include "Render/Renderer.h"

namespace Aurora
{

class BaseShader;
class Texture;

enum class ShaderValueType : uint8
{
    Float,
    Float2,
    Float3,
    Float4,
    Matrix4x4,
    Texture2D,
};

struct ShaderValue
{
    ShaderValueType type = ShaderValueType::Float;
    Vector4f vec = Vector4f::ZERO;
    Matrix4f mat = Matrix4f::IDENTITY;
    Texture* tex = nullptr;
};

class ShaderEffect
{
public:
    virtual ~ShaderEffect() = default;

    virtual const String& GetName() const = 0;
    virtual RendererType GetRendererType() const = 0;

    virtual bool HasParameter(const String& name, ShaderValueType expectedType) const = 0;

    virtual void BindProgram() const = 0;
    virtual bool ApplyParameter(const String& name, const ShaderValue& value) const = 0;
};

using ShaderEffectPtr = shared_ptr<ShaderEffect>;

ShaderEffectPtr CreateShaderEffectFromAsset(const String& shaderAssetPath, RendererType rendererType);

}  // namespace Aurora
