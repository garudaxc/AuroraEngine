#pragma once

#include "Shader/ShaderProgram.h"
#include "Render/ShadowRender.h"

#include <functional>

namespace Aurora
{

void RegisterDirectionalShadowCVars();

// The texture belongs to the pass. Consume it before the next Render or Reset.
struct DirectionalShadowFrame
{
    Matrix4f worldToClip = Matrix4f::IDENTITY;
    Texture* depth = nullptr;
    float texelWorldSize = 0.0f;
    float normalBias = 1.5f;
    float depthBias = 0.00025f;

    explicit operator bool() const { return depth != nullptr; }
};

class DirectionalShadowPass
{
public:
    static constexpr unsigned MapSize = 1024;
    static constexpr char CasterShaderId[] = "directional-shadow-caster";
    static constexpr char InstancedCasterShaderId[] = "directional-shadow-caster-instanced";

    DirectionalShadowPass();
    explicit DirectionalShadowPass(unsigned mapSizeOverride);
    ~DirectionalShadowPass();
    unsigned GetMapSize() const { return mapSize_; }
    DirectionalShadowFrame Render(const std::shared_ptr<const ShaderAsset>& casterShader,
        const AABB& sceneBounds, const Vector3f& directionToLight, const ShadowCasterDraw* casters,
        size_t count, std::string& error, bool snapToTexels = true,
        const std::shared_ptr<const ShaderAsset>& instancedCasterShader = nullptr,
        const std::function<bool(const Matrix4f& lightWorldToClip)>& extraCasters = {},
        const std::function<bool(const Matrix4f& lightWorldToClip)>& preRenderCompute = {});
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
    ShaderProgram::Parameter enabled_, worldToClip_, texelWorldSize_, normalBias_, depthBias_, texture_;
};

} // namespace Aurora
