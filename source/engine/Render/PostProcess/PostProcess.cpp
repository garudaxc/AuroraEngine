#include "Core/stdheader.h"
#include "Core/Profiler.h"
#include "Render/PostProcess/PostProcess.h"
#include "Render/Common/FullscreenDraw.h"

namespace Aurora
{

struct PostProcess::Resources
{
    uint64 deviceGeneration = 0;
    FullscreenTriangle triangle;
    FullscreenProgram fxaa;
    std::unique_ptr<RenderTarget> scene;
    ShaderProgram::Parameter sceneColor, viewportPixels;
};

PostProcess::PostProcess() = default;
PostProcess::~PostProcess() = default;

bool PostProcess::Create(IShaderAssetLibrary& assets, std::string& error)
{
    error.clear();
    const uint64 generation = GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0;
    if (!generation)
    {
        error = "The post-process pass requires a render device.";
        return false;
    }

    auto next = std::make_unique<Resources>();
    next->deviceGeneration = generation;
    if (!next->triangle.Create(error) || !next->fxaa.Create(assets, FxaaShaderId, next->triangle, error))
        return false;

    constexpr SamplerDesc linearClamp{TextureFilter::Linear, TextureAddress::Clamp,
        TextureAddress::Clamp, TextureAddress::Clamp};
    auto& fxaa = next->fxaa;
    next->sceneColor = fxaa.program.FindShaderResource(ShaderValueType::Texture2D, "SceneColor");
    next->viewportPixels = fxaa.program.Find(ShaderScope::View, "ViewportPixels");
    const auto sampler = fxaa.program.FindShaderResource(ShaderValueType::Sampler, "SceneSampler");
    if (!fxaa.material.SetTexture(next->sceneColor, nullptr) || !fxaa.material.SetSampler(sampler, &linearClamp) ||
        !fxaa.view.Set(next->viewportPixels, Vector4f(0, 0, 1, 1)))
    {
        error = "Invalid FXAA shader parameters.";
        return false;
    }
    resources_ = std::move(next);
    return true;
}

void PostProcess::Reset()
{
    resources_.reset();
}

bool PostProcess::TryDrawFxaa(unsigned width, unsigned height, const Viewport& viewport, const Color& clearColor,
    const std::function<void()>& drawScene, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("PostProcess::TryDrawFxaa", ProfileCategory::PostProcess);
    error.clear();
    if (!resources_ || !GRenderDevice || resources_->deviceGeneration != GRenderDevice->GetDeviceGeneration() ||
        !viewport.width || !viewport.height || viewport.x >= width || viewport.y >= height ||
        viewport.width > width - viewport.x || viewport.height > height - viewport.y)
    {
        error = "Invalid device or viewport for FXAA.";
        return false;
    }
    auto& device = *GRenderDevice;
    if (device.CaptureOutputState().handles[0] == 0)
    {
        error = "FXAA requires a bound output target.";
        return false;
    }

    auto& data = *resources_;
    if (!data.scene || data.scene->GetDesc().nWidth != width || data.scene->GetDesc().nHeight != height)
    {
        data.scene = device.CreateColorTarget(width, height, Surface::FMT_R8G8B8A8);
        if (!data.scene)
        {
            error = "Could not create the FXAA scene color target.";
            return false;
        }
    }

    {
        RenderPassDesc scenePass{};
        scenePass.colorTarget = data.scene.get();
        scenePass.useActiveDepth = true;
        scenePass.clearColor = true;
        scenePass.clearColorValue = clearColor;
        scenePass.debugName = "FxaaScene";
        const ScopedRenderPass sceneScope(device, scenePass);
        if (!sceneScope)
        {
            error = "Could not begin the FXAA scene pass.";
            return false;
        }
        drawScene();
    }

    {
        RenderPassDesc outputPass{};
        outputPass.useActiveColor = true;
        outputPass.resetBlendState = true;
        outputPass.debugName = "FxaaOutput";
        const ScopedRenderPass outputScope(device, outputPass);
        if (outputScope)
        {
            data.fxaa.view.Set(data.viewportPixels, Vector4f(static_cast<float>(viewport.x),
                static_cast<float>(viewport.y), static_cast<float>(viewport.x + viewport.width),
                static_cast<float>(viewport.y + viewport.height)));
            data.fxaa.material.SetTexture(data.sceneColor, data.scene.get());
            const bool drawn = data.fxaa.Draw(data.triangle);
            data.fxaa.material.SetTexture(data.sceneColor, nullptr);
            if (drawn)
                return true;
        }
    }

    // The failed resolve left the back buffer untouched. Clear depth before drawing the scene there.
    device.Clear(IRenderDevice::CLEAR_DEPTH_BUFFER);
    error = "Could not draw the FXAA output pass.";
    return false;
}

} // namespace Aurora
