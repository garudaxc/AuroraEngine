#include "Core/stdheader.h"
#include "Core/CmdSystem.h"
#include "Core/Profiler.h"
#include "Math/MathFunction.h"
#include "Render/Lighting/RtShadowPass.h"
#include "Render/RHI/Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace Aurora
{
namespace
{

struct RtShadowTraceParams
{
    std::array<float, 4> invViewProjRow0{};
    std::array<float, 4> invViewProjRow1{};
    std::array<float, 4> invViewProjRow2{};
    std::array<float, 4> invViewProjRow3{};
    std::array<float, 3> lightDirection{};
    float lightTanRadius = 0.0f;
    std::uint32_t targetWidth = 0;
    std::uint32_t targetHeight = 0;
    std::uint32_t sampleCount = 4;
    std::uint32_t frameIndex = 0;
    float bias = 0.006f;
    float maxDistance = 80.0f;
    float pad0 = 0.0f;
    float pad1 = 0.0f;
};

struct RtShadowDenoiseParams
{
    std::uint32_t targetWidth = 0;
    std::uint32_t targetHeight = 0;
    std::uint32_t stepSize = 1;
    std::uint32_t pad0 = 0;
    float depthSigma = 0.015f;
    float normalSigma = 64.0f;
    float pad1 = 0.0f;
    float pad2 = 0.0f;
};

static_assert(sizeof(RtShadowTraceParams) == 112);
static_assert(sizeof(RtShadowDenoiseParams) == 32);

float ClampFinite(float value, float low, float high, float fallback)
{
    if (!std::isfinite(value))
        return fallback;
    return std::clamp(value, low, high);
}

struct RtShadowCVars
{
    CVar<bool> enabled{"r.RTShadow.Enabled", true, CVarFlags::Engine,
        "Enable Ray-Traced Shadows on PC Vulkan ray-tracing GPUs."};
};

RtShadowCVars& GetRtShadowCVars()
{
    static RtShadowCVars variables;
    return variables;
}

} // namespace

void RegisterRtShadowCVars()
{
    GetRtShadowCVars();
}

RtShadowSettings RtShadowSettings::Sanitized() const
{
    RtShadowSettings out = *this;
    out.lightAngularRadiusDeg = ClampFinite(out.lightAngularRadiusDeg, 0.0f, 10.0f, 1.5f);
    out.bias = ClampFinite(out.bias, 0.0005f, 0.1f, 0.006f);
    out.maxDistance = ClampFinite(out.maxDistance, 1.0f, 500.0f, 80.0f);
    out.samplesPerPixel = std::clamp(out.samplesPerPixel, 1, 16);
    out.denoisePasses = std::clamp(out.denoisePasses, 0, 3);
    out.depthSigma = ClampFinite(out.depthSigma, 0.001f, 0.5f, 0.015f);
    out.normalSigma = ClampFinite(out.normalSigma, 1.0f, 256.0f, 64.0f);
    return out;
}

void RtShadowReceiver::Find(const ShaderProgram& program)
{
    enabled_ = program.Find(ShaderScope::View, "RtShadowEnabled");
    invTargetSize_ = program.Find(ShaderScope::View, "RtShadowInvTargetSize");
    texture_ = program.FindShaderResource(ShaderValueType::Texture2D, "ScreenShadowMap");
}

bool RtShadowReceiver::Apply(ShaderProgram::Parameters& view, ShaderProgram::Parameters& material,
    const RtShadowFrame& frame) const
{
    if (!enabled_)
        return true;

    bool ok = true;
    ok &= view.Set(enabled_, frame ? 1.0f : 0.0f);
    if (invTargetSize_) ok &= view.Set(invTargetSize_, frame.invTargetSize);
    if (texture_) ok &= material.SetTexture(texture_, frame ? frame.shadowTexture : nullptr);
    return ok;
}

struct RtShadowPass::Resources
{
    uint64 deviceGeneration = 0;
    unsigned width = 0;
    unsigned height = 0;
    std::uint32_t frameIndex = 0;

    std::unique_ptr<Texture> shadowPing;
    std::unique_ptr<Texture> shadowPong;

    std::shared_ptr<const ShaderAsset> traceAsset;
    std::shared_ptr<const ShaderAsset> denoiseAsset;
    std::unique_ptr<GPUShaderObject> traceShader;
    std::unique_ptr<GPUShaderObject> denoiseShader;
    std::unique_ptr<GPUBuffer> traceConstants;
    std::unique_ptr<GPUBuffer> denoiseConstants;

    bool EnsureTargets(unsigned w, unsigned h, std::string& error)
    {
        if (shadowPing && shadowPong && width == w && height == h)
            return true;

        Texture::Desc desc{};
        desc.nWidth = w;
        desc.nHeight = h;
        desc.nDepth = 1;
        desc.nMipLevels = 1;
        desc.nUsage = Surface::USAGE_DEFAULT;
        desc.nFormat = Surface::FMT_R32F;
        shadowPing = GRenderDevice->CreateComputeTexture(desc);
        shadowPong = GRenderDevice->CreateComputeTexture(desc);
        if (!shadowPing || !shadowPong)
        {
            desc.nFormat = Surface::FMT_R16F;
            shadowPing = GRenderDevice->CreateComputeTexture(desc);
            shadowPong = GRenderDevice->CreateComputeTexture(desc);
        }

        if (!shadowPing || !shadowPong)
        {
            shadowPing.reset();
            shadowPong.reset();
            width = height = 0;
            error = "RtShadowPass: could not allocate shadow compute textures.";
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
                error = "RtShadowPass: missing rt-shadow-trace compute shader.";
            return false;
        }
        denoiseAsset = assets.Load(DenoiseShaderId, error);
        if (!denoiseAsset || denoiseAsset->pass != ComputePass || denoiseAsset->compute.bytecode.empty())
        {
            if (error.empty())
                error = "RtShadowPass: missing rt-shadow-denoise compute shader.";
            return false;
        }

        traceShader = GRenderDevice->CreateShaderStage(ShaderStage::Compute, "rt-shadow-trace:CS",
            traceAsset->compute.bytecode.data(), traceAsset->compute.bytecode.size());
        denoiseShader = GRenderDevice->CreateShaderStage(ShaderStage::Compute, "rt-shadow-denoise:CS",
            denoiseAsset->compute.bytecode.data(), denoiseAsset->compute.bytecode.size());

        GPUBufferDesc traceCbDesc{};
        traceCbDesc.byteSize = sizeof(RtShadowTraceParams);
        traceCbDesc.usage = GPUBufferUsage::Dynamic;
        traceCbDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
        traceConstants = GRenderDevice->CreateBuffer(traceCbDesc);

        GPUBufferDesc denoiseCbDesc{};
        denoiseCbDesc.byteSize = sizeof(RtShadowDenoiseParams);
        denoiseCbDesc.usage = GPUBufferUsage::Dynamic;
        denoiseCbDesc.bindFlags = GPU_BUFFER_BIND_CONSTANT;
        denoiseConstants = GRenderDevice->CreateBuffer(denoiseCbDesc);

        if (!traceShader || !denoiseShader || !traceConstants || !denoiseConstants)
        {
            traceShader.reset();
            denoiseShader.reset();
            traceConstants.reset();
            denoiseConstants.reset();
            error = "RtShadowPass: could not create compute shader stages or constant buffers.";
            return false;
        }
        return true;
    }
};

RtShadowPass::RtShadowPass() = default;
RtShadowPass::~RtShadowPass() = default;

void RtShadowPass::Reset()
{
    resources_.reset();
}

RtShadowFrame RtShadowPass::Execute(IShaderAssetLibrary& assets, const RayTracingTLAS& tlas,
    const Texture& depthTarget, const Texture& normalTarget,
    const Matrix4f& invViewProjection, const Vector3f& directionToLight,
    unsigned width, unsigned height, const RtShadowSettings& settings, std::string& error)
{
    GA_PROFILE_SCOPE_CAT("RtShadowPass::Execute", ProfileCategory::Shadow);
    error.clear();
    if (!GRenderDevice || !GRenderDevice->SupportsRayTracing() || !settings.enabled || !width || !height)
        return {};

    if (!std::isfinite(directionToLight.x) || !std::isfinite(directionToLight.y) ||
        !std::isfinite(directionToLight.z))
        return {};
    const double lightLen = std::hypot(double(directionToLight.x), double(directionToLight.y),
        double(directionToLight.z));
    if (lightLen < 1e-6)
        return {};
    const Vector3f lightDir(float(directionToLight.x / lightLen),
        float(directionToLight.y / lightLen), float(directionToLight.z / lightLen));

    const uint64 generation = GRenderDevice->GetDeviceGeneration();
    if (!resources_ || resources_->deviceGeneration != generation)
    {
        resources_ = std::make_unique<Resources>();
        resources_->deviceGeneration = generation;
    }
    if (!resources_->EnsureTargets(width, height, error) || !resources_->EnsureShaders(assets, error))
        return {};

    const RtShadowSettings clean = settings.Sanitized();
    const float lightTanRadius = clean.lightAngularRadiusDeg > 0.001f
        ? std::tan(clean.lightAngularRadiusDeg * (Mathf::PI / 180.0f))
        : 0.0f;

    auto& r = *resources_;
    RtShadowTraceParams traceParams{};
    std::copy_n(invViewProjection.m + 0, 4, traceParams.invViewProjRow0.begin());
    std::copy_n(invViewProjection.m + 4, 4, traceParams.invViewProjRow1.begin());
    std::copy_n(invViewProjection.m + 8, 4, traceParams.invViewProjRow2.begin());
    std::copy_n(invViewProjection.m + 12, 4, traceParams.invViewProjRow3.begin());
    traceParams.lightDirection = {lightDir.x, lightDir.y, lightDir.z};
    traceParams.lightTanRadius = lightTanRadius;
    traceParams.targetWidth = width;
    traceParams.targetHeight = height;
    traceParams.sampleCount = lightTanRadius > 1e-5f ? static_cast<std::uint32_t>(clean.samplesPerPixel) : 1u;
    traceParams.frameIndex = r.frameIndex++;
    traceParams.bias = clean.bias;
    traceParams.maxDistance = clean.maxDistance;

    if (!GRenderDevice->UpdateBuffer(*r.traceConstants, &traceParams, sizeof(traceParams)))
    {
        error = "RtShadowPass: could not update trace constants.";
        return {};
    }

    const std::uint32_t groupsX = (width + 7u) / 8u;
    const std::uint32_t groupsY = (height + 7u) / 8u;

    const ComputeTlasBinding tlasBindings[] = {{0, &tlas}};
    const ComputeTextureBinding traceSrvs[] = {
        {1, {&depthTarget}},
        {2, {&normalTarget}},
    };
    const ComputeRWTextureBinding traceUavs[] = {{0, r.shadowPing.get(), 0}};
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
    traceDispatch.debugName = "RtShadowTrace";

    if (!GRenderDevice->DispatchCompute(traceDispatch))
    {
        error = "RtShadowPass: failed to dispatch rt-shadow-trace compute shader.";
        return {};
    }

    Texture* currentRead = r.shadowPing.get();
    Texture* currentWrite = r.shadowPong.get();
    if (clean.denoiseEnabled && clean.denoisePasses > 0 && lightTanRadius > 1e-5f)
    {
        for (int pass = 0; pass < clean.denoisePasses; ++pass)
        {
            RtShadowDenoiseParams denoiseParams{};
            denoiseParams.targetWidth = width;
            denoiseParams.targetHeight = height;
            denoiseParams.stepSize = 1u << static_cast<std::uint32_t>(pass);
            denoiseParams.depthSigma = clean.depthSigma;
            denoiseParams.normalSigma = clean.normalSigma;

            if (!GRenderDevice->UpdateBuffer(*r.denoiseConstants, &denoiseParams, sizeof(denoiseParams)))
            {
                error = "RtShadowPass: could not update denoise constants.";
                return {};
            }

            const ComputeTextureBinding denoiseSrvs[] = {
                {0, {currentRead}},
                {1, {&depthTarget}},
                {2, {&normalTarget}},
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
            denoiseDispatch.debugName = "RtShadowDenoise";

            if (!GRenderDevice->DispatchCompute(denoiseDispatch))
            {
                error = "RtShadowPass: failed to dispatch rt-shadow-denoise compute shader.";
                return {};
            }
            std::swap(currentRead, currentWrite);
        }
    }

    return RtShadowFrame{
        currentRead,
        true,
        Vector2f(1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height)),
    };
}

} // namespace Aurora
