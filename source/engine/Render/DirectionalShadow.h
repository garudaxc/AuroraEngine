#pragma once

#include "Shader/ShaderProgram.h"
#include "Render/ShadowRender.h"

namespace Aurora
{

void RegisterDirectionalShadowCVars();

// The texture belongs to the pass. Consume it before the next Render or Reset.
struct DirectionalShadowFrame
{
    Matrix4f worldToClip = Matrix4f::IDENTITY;
    Texture* depth = nullptr;

    explicit operator bool() const { return depth != nullptr; }
};

class DirectionalShadowPass
{
public:
    static constexpr unsigned MapSize = 1024;
    static constexpr char CasterShaderId[] = "directional-shadow-caster";

    DirectionalShadowPass();
    ~DirectionalShadowPass();
    DirectionalShadowFrame Render(const std::shared_ptr<const ShaderAsset>& casterShader,
        const AABB& sceneBounds, const Vector3f& directionToLight, const ShadowCasterDraw* casters,
        size_t count, std::string& error);
    void Reset();

private:
    struct Resources;
    unsigned mapSize_;
    RasterizerDesc rasterizer_;
    std::unique_ptr<Resources> resources_;
};

class DirectionalShadowReceiver
{
public:
    void Find(const ShaderProgram& program);
    explicit operator bool() const { return enabled_ && worldToClip_ && texture_; }
    bool Apply(ShaderProgram::Parameters& view, ShaderProgram::Parameters& material,
        const DirectionalShadowFrame& frame) const;

private:
    ShaderProgram::Parameter enabled_, worldToClip_, texture_;
};

} // namespace Aurora
