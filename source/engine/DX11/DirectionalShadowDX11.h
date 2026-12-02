#pragma once

#include "DX11/ShaderProgramDX11.h"
#include "Render/ShadowRender.h"

namespace Aurora
{

// The texture belongs to the pass. Consume it before the next Render or Reset.
struct DirectionalShadowFrameDX11
{
    Matrix4f worldToClip = Matrix4f::IDENTITY;
    Texture* depth = nullptr;

    explicit operator bool() const { return depth != nullptr; }
};

class DirectionalShadowPassDX11
{
public:
    static constexpr unsigned MapSize = 1024;
    static constexpr char CasterShaderId[] = "directional-shadow-caster";

    DirectionalShadowPassDX11();
    ~DirectionalShadowPassDX11();
    DirectionalShadowFrameDX11 Render(const std::shared_ptr<const ShaderAssetDX11>& casterShader,
        const AABB& sceneBounds, const Vector3f& directionToLight, const ShadowCasterDraw* casters,
        size_t count, std::string& error);
    void Reset();

private:
    struct Resources;
    std::unique_ptr<Resources> resources_;
};

class DirectionalShadowReceiverDX11
{
public:
    void Find(const ShaderProgramDX11& program);
    explicit operator bool() const { return enabled_ && worldToClip_ && texture_; }
    bool Apply(ShaderProgramDX11::Parameters& view, ShaderProgramDX11::Parameters& material,
        const DirectionalShadowFrameDX11& frame) const;

private:
    ShaderProgramDX11::Parameter enabled_, worldToClip_, texture_;
};

} // namespace Aurora
