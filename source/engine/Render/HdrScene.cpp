#include "Core/stdheader.h"
#include "Render/HdrScene.h"
#include "Render/FullscreenDraw.h"
#include "Render/StudioEnvironment.h"

#include <cmath>

namespace Aurora
{
struct HdrScene::Resources
{
    uint64 deviceGeneration = 0;
    FullscreenTriangle triangle;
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
    if (!next->triangle.Create(error) || !next->sky.Create(assets, SkyShaderId, next->triangle, error) ||
        !next->tonemap.Create(assets, TonemapShaderId, next->triangle, error))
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
        if (!data.sky.Draw(data.triangle))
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
    const bool drawn = data.tonemap.Draw(data.triangle);
    data.tonemap.material.SetTexture(data.sceneColor, nullptr);
    if (!drawn)
        error = "Could not draw the tonemap pass.";
    return drawn;
}

} // namespace Aurora
