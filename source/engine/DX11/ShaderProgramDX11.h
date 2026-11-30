#pragma once

#include "ShaderAssetsDX11.h"

#include <optional>
#include <string_view>

#include "Render/RenderState.h"

namespace Aurora
{
class CGeometry;
class CGPUGeometryBuffer;
class CVertexFactory;
class GPUShaderObject;
class RenderOperator;
class Texture;

class ShaderProgramDX11
{
public:
    class Parameters;
    class Parameter
    {
    public:
        explicit operator bool() const { return !layout_.expired(); }

    private:
        friend class ShaderProgramDX11;
        friend class Parameters;
        Parameter(const std::shared_ptr<const ShaderAssetDX11>& layout, ShaderScopeDX11 scope,
            ShaderValueType type, size_t index) : layout_(layout), scope_(scope), type_(type), index_(index) {}

        std::weak_ptr<const ShaderAssetDX11> layout_;
        ShaderScopeDX11 scope_ = ShaderScopeDX11::View;
        ShaderValueType type_ = ShaderValueType::Float;
        size_t index_ = 0;

    public:
        Parameter() = default;
    };

    class Parameters
    {
    public:
        bool Set(const Parameter& parameter, float value);
        bool Set(const Parameter& parameter, const Vector2f& value);
        bool Set(const Parameter& parameter, const Vector3f& value);
        bool Set(const Parameter& parameter, const Vector4f& value);
        bool Set(const Parameter& parameter, const Matrix4f& value);
        bool SetTexture(const Parameter& parameter, Texture* texture);
        bool SetSampler(const Parameter& parameter, const SamplerDesc* sampler);

    private:
        friend class ShaderProgramDX11;
        struct Constant
        {
            ShaderValueType type;
            std::array<float, 16> values{};
        };
        bool Matches(const Parameter& parameter, ShaderValueType type) const;
        bool SetConstant(const Parameter& parameter, ShaderValueType type, const float* values);
        std::shared_ptr<const ShaderAssetDX11> asset_;
        ShaderScopeDX11 scope_ = ShaderScopeDX11::View;
        std::vector<Constant> constants_;
        std::vector<Texture*> textures_;
        std::vector<std::optional<SamplerDesc>> samplers_;
    };

    ShaderProgramDX11();
    ~ShaderProgramDX11();
    bool Create(std::shared_ptr<const ShaderAssetDX11> asset, std::string& error);
    bool Prepare(const CVertexFactory& factory) const;
    Parameter Find(ShaderScopeDX11 scope, std::string_view name) const;
    Parameter FindResource(ShaderValueType type, std::string_view name) const;
    Parameters MakeParameters(ShaderScopeDX11 scope) const;
    bool Draw(const RenderOperator& draw, const Parameters& view,
        const Parameters& material, const Parameters& object);

private:
    struct DeviceProgram;
    std::unique_ptr<DeviceProgram> program_;
};

CGPUGeometryBuffer* CreateShaderGeometryDX11(const CGeometry* geometry, CVertexFactory* factory,
    bool dynamicVertices = false);
bool UpdateShaderVerticesDX11(CGPUGeometryBuffer& geometry, const void* vertices, std::size_t byteCount);

} // namespace Aurora
