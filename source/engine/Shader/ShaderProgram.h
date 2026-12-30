#pragma once

#include "Shader/ShaderAsset.h"
#include "Render/RHI/RenderState.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Aurora
{
class CVertexFactory;
struct IndirectDrawDesc;
class RenderOperator;
class Texture;

class ShaderProgram
{
public:
    class Parameters;
    class Parameter
    {
    public:
        explicit operator bool() const { return !layout_.expired(); }

    private:
        friend class ShaderProgram;
        friend class Parameters;
        Parameter(const std::shared_ptr<const ShaderAsset>& layout, ShaderScope scope,
            ShaderValueType type, size_t index) : layout_(layout), scope_(scope), type_(type), index_(index) {}

        std::weak_ptr<const ShaderAsset> layout_;
        ShaderScope scope_ = ShaderScope::View;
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
        friend class ShaderProgram;
        struct Constant
        {
            ShaderValueType type;
            std::array<float, 16> values{};
        };
        bool Matches(const Parameter& parameter, ShaderValueType type) const;
        bool SetConstant(const Parameter& parameter, ShaderValueType type, const float* values);
        std::shared_ptr<const ShaderAsset> asset_;
        ShaderScope scope_ = ShaderScope::View;
        std::vector<Constant> constants_;
        std::vector<Texture*> textures_;
        std::vector<std::optional<SamplerDesc>> samplers_;
    };

    ShaderProgram();
    ~ShaderProgram();
    ShaderProgram(ShaderProgram&&) noexcept;
    ShaderProgram& operator=(ShaderProgram&&) noexcept;
    bool Create(std::shared_ptr<const ShaderAsset> asset, std::string& error);
    bool Prepare(const CVertexFactory& factory) const;
    Parameter Find(ShaderScope scope, std::string_view name) const;
    Parameter FindShaderResource(ShaderValueType type, std::string_view name) const;
    Parameters MakeParameters(ShaderScope scope) const;
    bool Draw(const RenderOperator& draw, const Parameters& view,
        const Parameters& material, const Parameters& object);
    bool DrawIndirect(const IndirectDrawDesc& draw, const Parameters& view,
        const Parameters& material, const Parameters& object);

private:
    bool BindGraphicsState(const Parameters& view, const Parameters& material, const Parameters& object);
    void UnbindGraphicsResources();
    struct DeviceProgram;
    std::unique_ptr<DeviceProgram> program_;
};

} // namespace Aurora
