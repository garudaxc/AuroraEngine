#pragma once

#include "Shader/ShaderProgram.h"
#include "Render/Lighting/ShadowRender.h"

#include <functional>

namespace Aurora
{

void RegisterDirectionalShadowCVars();
unsigned ShadowCascadeQuality();
unsigned ShadowCascadeDebugMode();
unsigned ShadowMaxSize();
unsigned ShadowCascadeTileSize(unsigned quality);
unsigned ShadowPcfSamples(unsigned cascadeCount);

// Shared by the depth prepass and regular, instanced and indirect shadow draws.
class ShadowDepthProgram
{
public:
    bool Bind(const std::shared_ptr<const ShaderAsset>& asset, const CVertexFactory* factory, std::string& error);
    void Reset() { *this = ShadowDepthProgram{}; }
    explicit operator bool() const { return program_ != nullptr; }
    bool Draw(const RenderOperator& op, const Matrix4f& vp, const Matrix4f& world,
        Texture* texture = nullptr, float cutoff = 0, float opacityScale = 1, bool opacityRed = false);
    bool DrawIndirect(const IndirectDrawDesc& op, const Matrix4f& vp,
        Texture* texture = nullptr, float cutoff = 0, float opacityScale = 1);

private:
    bool Set(const Matrix4f& vp, const Matrix4f& world, Texture* texture, float cutoff, float opacityScale,
        bool opacityRed = false);

    std::unique_ptr<ShaderProgram> program_;
    ShaderProgram::Parameters view_, material_, object_;
    ShaderProgram::Parameter viewProj_, world_, opacity_, cutoff_, factors_, baseColor_, redCoverage_, sampler_;
};

struct ViewLights;
class LocalShadowAtlas
{
public:
    bool Render(ViewLights& lights, unsigned tileSize, const std::vector<ShadowCasterDraw>& casters,
        const std::shared_ptr<const ShaderAsset>& standard, const std::shared_ptr<const ShaderAsset>& instanced,
        std::string& error);

private:
    std::unique_ptr<RenderTarget> depth_;
    ShadowDepthProgram standard_, instanced_;
};

// The texture belongs to the pass. Consume it before the next Render or Reset.
struct DirectionalShadowFrame
{
    Matrix4f worldToClip = Matrix4f::IDENTITY;
    Texture* depth = nullptr;
    float texelWorldSize = 0.0f;
    float normalBias = 1.5f;
    float depthBias = 0.00025f;
    ShadowCascadeSet cascades;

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
    unsigned GetMapSize() const;
    DirectionalShadowFrame Render(const std::shared_ptr<const ShaderAsset>& casterShader,
        const AABB& sceneBounds, const Vector3f& directionToLight, const ShadowCasterDraw* casters,
        size_t count, std::string& error, bool snapToTexels = true,
        const std::shared_ptr<const ShaderAsset>& instancedCasterShader = nullptr,
        const std::function<bool(const Matrix4f& lightWorldToClip)>& extraCasters = {},
        const std::function<bool(const Matrix4f& lightWorldToClip)>& preRenderCompute = {},
        const ShadowCascadeSet* cascades = nullptr);
    bool ExportTile(unsigned index, std::vector<std::uint8_t>& rgba, uint32& width, uint32& height,
        float& minDepth, float& maxDepth, std::string& error) const;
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
    ShaderProgram::Parameter cascadeCount_, splits_, blends_, sizes_, biases_, viewDepth_, debugMode_, pcfSamples_;
    std::array<ShaderProgram::Parameter, 3> matrices_;
};

} // namespace Aurora
