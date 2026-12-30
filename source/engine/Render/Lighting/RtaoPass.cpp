#include "Core/stdheader.h"
#include "Core/CmdSystem.h"
#include "Core/Profiler.h"
#include "Render/Lighting/RtaoPass.h"
#include "Render/RHI/Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace Aurora
{
namespace
{

struct RtaoTraceParams
{
    std::array<float, 4> invViewProjRow0{};
    std::array<float, 4> invViewProjRow1{};
    std::array<float, 4> invViewProjRow2{};
    std::array<float, 4> invViewProjRow3{};
    std::uint32_t targetWidth = 0;
    std::uint32_t targetHeight = 0;
    std::uint32_t sampleCount = 4;
    std::uint32_t frameIndex = 0;
    float radius = 0.75f;
    float bias = 0.008f;
    float power = 1.35f;
    float pad0 = 0.0f;
};

struct RtaoDenoiseParams
{
    std::uint32_t targetWidth = 0;
    std::uint32_t targetHeight = 0;
    std::uint32_t stepSize = 1;
    std::uint32_t pad0 = 0;
    float depthSigma = 0.02f;
    float normalSigma = 64.0f;
    float pad1 = 0.0f;
    float pad2 = 0.0f;
};

static_assert(sizeof(RtaoTraceParams) == 96);
static_assert(sizeof(RtaoDenoiseParams) == 32);

float ClampFinite(float value, float low, float high, float fallback)
{
    if (!std::isfinite(value))
        return fallback;
    return std::clamp(value, low, high);
}

struct RtaoCVars
{
    CVar<bool> enabled{"r.RTAO.Enabled", true, CVarFlags::Engine,
        "Enable Ray-Traced Ambient Occlusion on PC Vulkan ray-tracing GPUs."};
};

RtaoCVars& GetRtaoCVars()
{
    static RtaoCVars variables;
    return variables;
}

} // namespace

void RegisterRtaoCVars()
{
    GetRtaoCVars();
}

RtaoSettings RtaoSettings::Sanitized() const
{
    RtaoSettings out = *this;
    out.radius = ClampFinite(out.radius, 0.05f, 8.0f, 0.75f);
    out.bias = ClampFinite(out.bias, 0.0005f, 0.1f, 0.008f);
    out.intensity = ClampFinite(out.intensity, 0.0f, 2.0f, 1.0f);
    out.power = ClampFinite(out.power, 0.5f, 4.0f, 1.35f);
    out.samplesPerPixel = std::clamp(out.samplesPerPixel, 1, 16);
    out.denoisePasses = std::clamp(out.denoisePasses, 0, 3);
    out.depthSigma = ClampFinite(out.depthSigma, 0.001f, 0.5f, 0.02f);
    out.normalSigma = ClampFinite(out.normalSigma, 1.0f, 256.0f, 64.0f);
    return out;
}

void RtaoReceiver::Find(const ShaderProgram& program)
{
    enabled_ = program.Find(ShaderScope::View, "RtaoEnabled");
    strength_ = program.Find(ShaderScope::View, "RtaoStrength");
    invTargetSize_ = program.Find(ShaderScope::View, "RtaoInvTargetSize");
    texture_ = program.FindShaderResource(ShaderValueType::Texture2D, "ScreenAoMap");
}

bool RtaoReceiver::Apply(ShaderProgram::Parameters& view, ShaderProgram::Parameters& material,
    const RtaoFrame& frame) const
{
    if (!enabled_)
        return true;

    bool ok = true;
    ok &= view.Set(enabled_, frame ? 1.0f : 0.0f);
    if (strength_) ok &= view.Set(strength_, frame ? frame.strength : 0.0f);
    if (invTargetSize_) ok &= view.Set(invTargetSize_, frame.invTargetSize);
    if (texture_) ok &= material.SetTexture(texture_, frame ? frame.aoTexture : nullptr);
    return ok;
}

struct RtaoPass::Resources
{
    uint64 deviceGeneration = 0;
    unsigned width = 0;
    unsigned height = 0;
    std::uint32_t frameIndex = 0;

    std::unique_ptr<RenderTarget> normalTarget;
    std::unique_ptr<RenderTarget> depthTarget;
    std::unique_ptr<Texture> aoPing;
    std::unique_ptr<Texture> aoPong;

    std::shared_ptr<const ShaderAsset> traceAsset;
    std::shared_ptr<const ShaderAsset> denoiseAsset;
    std::unique_ptr<GPUShaderObject> traceShader;
    std::unique_ptr<GPUShaderObject> denoiseShader;
    std::unique_ptr<GPUBuffer> traceConstants;
    std::unique_ptr<GPUBuffer> denoiseConstants;
    bool gbufferActive = false;

    bool EnsureTargets(unsigned w, unsigned h, std::string& error)
    {
        if (normalTarget && depthTarget && aoPing && aoPong && width == w && height == h)
            return true;

        normalTarget = GRenderDevice->CreateColorTarget(w, h, Surface::FMT_A16B16G16R16F);
        depthTarget = GRenderDevice->CreateDepthTarget(w, h, Surface::FMT_D32F);

        Texture::Desc aoDesc{};
        aoDesc.nWidth = w;
        aoDesc.nHeight = h;
        aoDesc.nDepth = 1;
        aoDesc.nMipLevels = 1;
        aoDesc.nUsage = Surface::USAGE_DEFAULT;
        aoDesc.nFormat = Surface::FMT_R32F;
        aoPing = GRenderDevice->CreateComputeTexture(aoDesc);
        aoPong = GRenderDevice->CreateComputeTexture(aoDesc);
        if (!aoPing || !aoPong)
        {
            aoDesc.nFormat = Surface::FMT_R16F;
            aoPing = GRenderDevice->CreateComputeTexture(aoDesc);
            aoPong = GRenderDevice->CreateComputeTexture(aoDesc);
        }

        if (!normalTarget || !depthTarget || !aoPing || !aoPong)
        {
            normalTarget.reset();
            depthTarget.reset();
            aoPing.reset();
            aoPong.reset();
            width = height = 0;
            error = "RtaoPass: could not allocate G-Buffer or AO compute textures.";
            return false;
        }
        width = w;
        height = h;
        return true;
    }

    bool EnsureShaders(IShaderAssetLibrary& assets, std::string& error)
    {
        if (traceShader && denoiseShader && traceConstants && denoiseConstants)
            return true;

        traceAsset = assets.Load(TraceShaderId, error);
        if (!traceAsset || traceAsset->pass != ComputePass || traceAsset->compute.bytecode.empty())
        {
            if (error.empty())
                error = "RtaoPass: missing rtao-trace compute shader.";
            return false;
        }
        denoiseAsset = assets.Load(DenoiseShaderId, error);
        if (!denoiseAsset || denoiseAsset->pass != ComputePass || denoiseAsset->compute.bytecode.empty())
        {
            if (error.empty())
                error = "RtaoPass: missing rtao-denoise compute shader.";
            return false;
        }

        traceShader = GRenderDevice->CreateShaderStage(ShaderStage::Compute, "rtao-trace:CS",
            traceAsset->compute.bytecode.data(), traceAsset->compute.bytecode.size());
        denoiseShader = GRenderDevice->CreateShaderStage(ShaderStage::Compute, "rtao-denoise:CS",
            denoiseAsset->compute.bytecode.data(), denoiseAsset->compute.bytecode.size());

        GPUBufferDesc traceCbDesc{};
        traceCbDesc.byteSize = sizeof(RtaoTraceParams);
        traceCbDesc.usage = GPUBufferUsage::Dynamic;
        traceCbDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
        traceConstants = GRenderDevice->CreateBuffer(traceCbDesc);

        GPUBufferDesc denoiseCbDesc{};
        denoiseCbDesc.byteSize = sizeof(RtaoDenoiseParams);
        denoiseCbDesc.usage = GPUBufferUsage::Dynamic;
        denoiseCbDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
        denoiseConstants = GRenderDevice->CreateBuffer(denoiseCbDesc);

        if (!traceShader || !denoiseShader || !traceConstants || !denoiseConstants)
        {
            traceShader.reset();
            denoiseShader.reset();
            traceConstants.reset();
            denoiseConstants.reset();
            error = "RtaoPass: could not create compute shader stages or constant buffers.";
            return false;
        }
        return true;
    }
};

RtaoPass::RtaoPass() = default;
RtaoPass::~RtaoPass() = default;

void RtaoPass::Reset()
{
    resources_.reset();
}

RenderTarget* RtaoPass::NormalTarget() const
{
    return resources_ ? resources_->normalTarget.get() : nullptr;
}

RenderTarget* RtaoPass::DepthTarget() const
{
    return resources_ ? resources_->depthTarget.get() : nullptr;
}

bool RtaoPass::BeginGBufferPass(unsigned width, unsigned height, std::string& error)
{
    error.clear();
    if (!GRenderDevice || !GRenderDevice->SupportsRayTracing() || !width || !height)
        return false;

    const uint64 generation = GRenderDevice->GetDeviceGeneration();
    if (!resources_ || resources_->deviceGeneration != generation)
    {
        resources_ = std::make_unique<Resources>();
        resources_->deviceGeneration = generation;
    }
    if (!resources_->EnsureTargets(width, height, error))
        return false;

    RenderPassDesc pass{};
    pass.colorTarget = resources_->normalTarget.get();
    pass.depthTarget = resources_->depthTarget.get();
    pass.clearColor = true;
    pass.clearColorValue = Color(0.0f, 0.0f, 0.0f, 0.0f);
    pass.clearDepth = true;
    pass.clearDepthValue = 1.0f;
    pass.viewportWidth = width;
    pass.viewportHeight = height;
    pass.resetBlendState = true;
    pass.overrideDepthStencil = true;
    pass.depthStencilDesc = {true, true, CompareFunc::LessEqual, false};
    pass.debugName = "RtaoGBuffer";
    if (!GRenderDevice->BeginRenderPass(pass))
    {
        error = "RtaoPass: failed to begin G-Buffer render pass.";
        return false;
    }
    resources_->gbufferActive = true;
    return true;
}

void RtaoPass::EndGBufferPass()
{
    if (resources_ && resources_->gbufferActive)
    {
        GRenderDevice->EndRenderPass();
        resources_->gbufferActive = false;
    }
}

RtaoFrame RtaoPass::Execute(IShaderAssetLibrary& assets, const RayTracingTLAS& tlas,
    const Matrix4f& invViewProjection, unsigned width, unsigned height,
    const RtaoSettings& settings, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("RtaoPass::Execute", ProfileCategory::Render);
    error.clear();
    if (!GRenderDevice || !GRenderDevice->SupportsRayTracing() || !settings.enabled || !width || !height)
        return {};

    const uint64 generation = GRenderDevice->GetDeviceGeneration();
    if (!resources_ || resources_->deviceGeneration != generation)
    {
        error = "RtaoPass: G-Buffer pass must run before Execute.";
        return {};
    }
    if (!resources_->EnsureTargets(width, height, error) || !resources_->EnsureShaders(assets, error))
        return {};

    const RtaoSettings clean = settings.Sanitized();
    auto& r = *resources_;

    RtaoTraceParams traceParams{};
    std::copy_n(invViewProjection.m + 0, 4, traceParams.invViewProjRow0.begin());
    std::copy_n(invViewProjection.m + 4, 4, traceParams.invViewProjRow1.begin());
    std::copy_n(invViewProjection.m + 8, 4, traceParams.invViewProjRow2.begin());
    std::copy_n(invViewProjection.m + 12, 4, traceParams.invViewProjRow3.begin());
    traceParams.targetWidth = width;
    traceParams.targetHeight = height;
    traceParams.sampleCount = static_cast<std::uint32_t>(clean.samplesPerPixel);
    traceParams.frameIndex = r.frameIndex++;
    traceParams.radius = clean.radius;
    traceParams.bias = clean.bias;
    traceParams.power = clean.power;

    if (!GRenderDevice->UpdateBuffer(*r.traceConstants, &traceParams, sizeof(traceParams)))
    {
        error = "RtaoPass: could not update trace constants.";
        return {};
    }

    const std::uint32_t groupsX = (width + 7u) / 8u;
    const std::uint32_t groupsY = (height + 7u) / 8u;

    const ComputeTlasBinding tlasBindings[] = {{0, &tlas}};
    const ComputeTextureBinding traceSrvs[] = {
        {1, {r.depthTarget.get()}},
        {2, {r.normalTarget.get()}},
    };
    const ComputeRWTextureBinding traceUavs[] = {{0, r.aoPing.get(), 0}};
    const ComputeBufferBinding traceCbs[] = {{0, r.traceConstants.get()}};

    ComputeDispatchDesc traceDispatch{};
    traceDispatch.shader = r.traceShader.get();
    traceDispatch.constantBuffers = traceCbs;
    traceDispatch.constantCount = 1;
    traceDispatch.srvTextures = traceSrvs;
    traceDispatch.srvTextureCount = static_cast<std::uint32_t>(std::size(traceSrvs));
    traceDispatch.uavTextures = traceUavs;
    traceDispatch.uavTextureCount = 1;
    traceDispatch.tlasBindings = tlasBindings;
    traceDispatch.tlasCount = 1;
    traceDispatch.groupCountX = groupsX;
    traceDispatch.groupCountY = groupsY;
    traceDispatch.groupCountZ = 1;
    traceDispatch.recordInFrame = true;
    traceDispatch.debugName = "RtaoTrace";

    if (!GRenderDevice->DispatchCompute(traceDispatch))
    {
        error = "RtaoPass: failed to dispatch rtao-trace compute shader.";
        return {};
    }

    Texture* currentRead = r.aoPing.get();
    Texture* currentWrite = r.aoPong.get();
    if (clean.denoiseEnabled && clean.denoisePasses > 0)
    {
        for (int pass = 0; pass < clean.denoisePasses; ++pass)
        {
            RtaoDenoiseParams denoiseParams{};
            denoiseParams.targetWidth = width;
            denoiseParams.targetHeight = height;
            denoiseParams.stepSize = 1u << static_cast<std::uint32_t>(pass);
            denoiseParams.depthSigma = clean.depthSigma;
            denoiseParams.normalSigma = clean.normalSigma;

            if (!GRenderDevice->UpdateBuffer(*r.denoiseConstants, &denoiseParams, sizeof(denoiseParams)))
            {
                error = "RtaoPass: could not update denoise constants.";
                return {};
            }

            const ComputeTextureBinding denoiseSrvs[] = {
                {0, {currentRead}},
                {1, {r.depthTarget.get()}},
                {2, {r.normalTarget.get()}},
            };
            const ComputeRWTextureBinding denoiseUavs[] = {{0, currentWrite, 0}};
            const ComputeBufferBinding denoiseCbs[] = {{0, r.denoiseConstants.get()}};

            ComputeDispatchDesc denoiseDispatch{};
            denoiseDispatch.shader = r.denoiseShader.get();
            denoiseDispatch.constantBuffers = denoiseCbs;
            denoiseDispatch.constantCount = 1;
            denoiseDispatch.srvTextures = denoiseSrvs;
            denoiseDispatch.srvTextureCount = static_cast<std::uint32_t>(std::size(denoiseSrvs));
            denoiseDispatch.uavTextures = denoiseUavs;
            denoiseDispatch.uavTextureCount = 1;
            denoiseDispatch.groupCountX = groupsX;
            denoiseDispatch.groupCountY = groupsY;
            denoiseDispatch.groupCountZ = 1;
            denoiseDispatch.recordInFrame = true;
            denoiseDispatch.debugName = "RtaoDenoise";

            if (!GRenderDevice->DispatchCompute(denoiseDispatch))
            {
                error = "RtaoPass: failed to dispatch rtao-denoise compute shader.";
                return {};
            }
            std::swap(currentRead, currentWrite);
        }
    }

    return RtaoFrame{
        currentRead,
        true,
        clean.intensity,
        Vector2f(1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height)),
    };
}

} // namespace Aurora
