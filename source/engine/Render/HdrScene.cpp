#include "Core/stdheader.h"
#include "Render/HdrScene.h"
#include "Render/StudioEnvironment.h"
#include "Render/Renderer.h"
#include "Scene/CGeometry.h"

#include <cmath>
#include <cstring>

namespace Aurora
{
namespace
{
constexpr RasterizerDesc FullscreenRasterizer{false, CullMode::None, FillMode::Solid};

struct FullscreenProgram
{
    ShaderProgram program;
    ShaderProgram::Parameters view, material, object;

    bool Create(IShaderAssetLibrary& assets, const char* id, const CVertexFactory& factory, std::string& error)
    {
        auto asset = assets.Load(id, error);
        if (!asset)
            return false;
        if (asset->pass != FullscreenPass)
        {
            error = asset->id + ": expected a Fullscreen pass.";
            return false;
        }
        if (!program.Create(std::move(asset), error))
            return false;
        if (!program.Prepare(factory))
        {
            error = std::string(id) + ": incompatible fullscreen vertex layout.";
            return false;
        }
        view = program.MakeParameters(ShaderScope::View);
        material = program.MakeParameters(ShaderScope::Material);
        object = program.MakeParameters(ShaderScope::Draw);
        return true;
    }

    bool Draw(const RenderOperator& triangle) { return program.Draw(triangle, view, material, object); }
};
} // namespace

struct HdrScene::Resources
{
    uint64 deviceGeneration = 0;
    CVertexFactory factory;
    std::unique_ptr<CGPUGeometryBuffer> geometry;
    std::unique_ptr<RenderTarget> target;
    FullscreenProgram sky, tonemap;
    ShaderProgram::Parameter clipToSky, exposure, sceneColor;
};

HdrScene::HdrScene() = default;
HdrScene::~HdrScene() = default;

bool HdrScene::Create(IShaderAssetLibrary& assets, Texture& skyCube, std::string& error)
{
    error.clear();
    const uint64 generation = GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0;
    if (!GRenderDevice || generation == 0)
    {
        error = "The HDR scene pass requires a render device.";
        return false;
    }

    auto next = std::make_unique<Resources>();
    next->deviceGeneration = generation;
    next->factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    next->factory.mStride = 3 * sizeof(float);
    const float positions[] = {-1, -1, 0, -1, 3, 0, 3, -1, 0};
    const uint32_t indices[] = {0, 1, 2};
    CGeometry triangle(3, 1);
    std::memcpy(triangle.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), positions, sizeof(positions));
    std::memcpy(triangle.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), indices, sizeof(indices));
    next->geometry = GRenderDevice->CreateGeometryBuffer(&triangle, &next->factory, GeometryBufferDesc{true, false});
    if (!next->geometry)
    {
        error = "Could not create the fullscreen triangle.";
        return false;
    }
    if (!next->sky.Create(assets, SkyShaderId, next->factory, error) ||
        !next->tonemap.Create(assets, TonemapShaderId, next->factory, error))
        return false;

    next->clipToSky = next->sky.program.Find(ShaderScope::View, "ClipToSky");
    const auto radiance = next->sky.program.FindShaderResource(ShaderValueType::TextureCube, "EnvironmentRadiance");
    const auto sampler = next->sky.program.FindShaderResource(ShaderValueType::Sampler, "EnvironmentSampler");
    next->exposure = next->tonemap.program.Find(ShaderScope::View, "ExposureEV");
    next->sceneColor = next->tonemap.program.FindShaderResource(ShaderValueType::Texture2D, "SceneColor");
    if (!next->sky.view.Set(next->clipToSky, Matrix4f::IDENTITY) ||
        !next->sky.material.SetTexture(radiance, &skyCube) ||
        !next->sky.material.SetSampler(sampler, &StudioEnvironment::Sampler) ||
        !next->tonemap.view.Set(next->exposure, 0.0f) || !next->tonemap.material.SetTexture(next->sceneColor, nullptr))
    {
        error = "Invalid sky or tonemap Shader parameters.";
        return false;
    }
    resources_ = std::move(next);
    return true;
}

void HdrScene::Reset()
{
    resources_.reset();
}

bool HdrScene::Draw(unsigned width, unsigned height, const Matrix4f* clipToSky, float exposureEv,
    const std::function<void()>& drawOpaque, std::string& error)
{
    error.clear();
    if (!resources_ || !GRenderDevice ||
        resources_->deviceGeneration != GRenderDevice->GetDeviceGeneration() || !width || !height)
    {
        error = "Invalid device or size for the HDR scene pass.";
        return false;
    }
    if (!std::isfinite(exposureEv) || exposureEv < -8.0f || exposureEv > 8.0f)
    {
        error = "The HDR scene exposure must be between -8 and 8 EV.";
        return false;
    }
    if (GRenderDevice->CaptureOutputState().handles[0] == 0)
    {
        error = "The HDR scene pass requires a bound output target.";
        return false;
    }

    auto& data = *resources_;
    if (!data.target || data.target->GetDesc().nWidth != width || data.target->GetDesc().nHeight != height)
    {
        auto target = GRenderDevice->CreateColorTarget(width, height, Surface::FMT_A16B16G16R16F);
        if (!target)
        {
            error = "Could not create the RGBA16F scene target.";
            return false;
        }
        data.target = std::move(target);
    }

    const RenderOperator triangle(data.geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &data.factory);
    const Color clearZero(0.0f, 0.0f, 0.0f, 0.0f);
    bool targetCleared = false;

    if (clipToSky)
    {
        RenderPassDesc skyPass{};
        skyPass.colorTarget = data.target.get();
        skyPass.clearColor = true;
        skyPass.clearColorValue = clearZero;
        skyPass.resetBlendState = true;
        const ScopedRenderPass skyScope(*GRenderDevice, skyPass);
        if (!skyScope)
        {
            error = "Could not begin the HDR studio sky pass.";
            return false;
        }
        targetCleared = true;
        data.sky.view.Set(data.clipToSky, *clipToSky);
        if (!GRenderDevice->SetRasterizerState(FullscreenRasterizer) || !data.sky.Draw(triangle))
        {
            error = "Could not draw the studio sky.";
            return false;
        }
    }

    if (drawOpaque)
    {
        RenderPassDesc opaquePass{};
        opaquePass.colorTarget = data.target.get();
        opaquePass.useActiveDepth = true;
        opaquePass.clearColor = !targetCleared;
        opaquePass.clearColorValue = clearZero;
        const ScopedRenderPass opaqueScope(*GRenderDevice, opaquePass);
        if (!opaqueScope)
        {
            error = "Could not begin the HDR opaque pass.";
            return false;
        }
        targetCleared = true;
        drawOpaque();
    }

    if (!targetCleared)
    {
        RenderPassDesc clearPass{};
        clearPass.colorTarget = data.target.get();
        clearPass.clearColor = true;
        clearPass.clearColorValue = clearZero;
        const ScopedRenderPass clearScope(*GRenderDevice, clearPass);
        if (!clearScope)
        {
            error = "Could not clear the HDR scene target.";
            return false;
        }
    }

    RenderPassDesc tonemapPass{};
    tonemapPass.useActiveColor = true;
    tonemapPass.resetBlendState = true;
    const ScopedRenderPass tonemapScope(*GRenderDevice, tonemapPass);
    if (!tonemapScope)
    {
        error = "Could not begin the HDR tonemap pass.";
        return false;
    }

    data.tonemap.view.Set(data.exposure, exposureEv);
    data.tonemap.material.SetTexture(data.sceneColor, data.target.get());
    const bool drawn = GRenderDevice->SetRasterizerState(FullscreenRasterizer) && data.tonemap.Draw(triangle);
    data.tonemap.material.SetTexture(data.sceneColor, nullptr);
    if (!drawn)
        error = "Could not draw the tonemap pass.";
    return drawn;
}

} // namespace Aurora
