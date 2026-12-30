#include "Core/stdheader.h"
#include "Render/Environment/CloudBake.h"
#include "Render/Pipeline/ViewTimings.h"
#include "Core/CmdSystem.h"
#include "Render/Environment/PhysicalSky.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Scene/SceneComponents.h"

namespace Aurora
{
namespace
{
struct CloudOptions
{
    CVar<int> quality{"r.Clouds.Quality", 2, CVarFlags::Engine, {0, 2},
        "Static cloud map: 0 off, 1 low (1024x256), 2 standard (2048x512)."};
    CVar<int> width{"r.Clouds.Width", 0, CVarFlags::Engine,
        [](const int& x) { return x == 0 || (x >= 64 && x <= 4096 && x % 4 == 0); },
        "Width of the 4:1 cloud map (64..4096, multiple of four). 0 follows the quality preset."};
    CVar<int> viewSteps{"r.Clouds.ViewSteps", 0, CVarFlags::Engine, {0,128},
        "View-ray steps. 0 uses the quality preset (32 or 48)."};
    CVar<int> shadowSteps{"r.Clouds.ShadowSteps", 0, CVarFlags::Engine, {0,32},
        "Light-ray steps. 0 uses the quality preset (4 or 6)."};
};
CloudOptions& Settings()
{
    static CloudOptions options;
    return options;
}

bool LoadProgram(IShaderAssetLibrary& assets, const char* name, std::unique_ptr<GPUShaderObject>& out)
{
    if (out) return true;
    std::string error;
    auto asset = assets.Load(name, error);
    if (!asset || asset->compute.bytecode.empty()) return false;
    const auto& code = asset->compute.bytecode;
    out = GRenderDevice->CreateShaderStage(ShaderStage::Compute, name, code.data(), code.size());
    return out != nullptr;
}

std::unique_ptr<Texture> CreateHalfMap(uint32 width, uint32 height)
{
    Texture::Desc desc{};
    desc.nWidth = width;
    desc.nHeight = height;
    desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_A16B16G16R16F;
    return GRenderDevice->CreateComputeTexture(desc);
}

template<typename T>
std::unique_ptr<GPUBuffer> Constants(const T& p)
{
    static_assert(sizeof(T) % 16 == 0);
    GPUBufferDesc d{};
    d.byteSize = sizeof(T);
    d.usage = GPUBufferUsage::Dynamic;
    d.bindFlags = GPU_BUFFER_BIND_CONSTANT;
    return GRenderDevice->CreateBuffer(d, &p);
}

bool RunBake(const char* name, GPUShaderObject* shader, GPUBuffer* params, Texture* output,
    const ComputeTextureBinding* inputs = nullptr, uint32 count = 0)
{
    const ComputeBufferBinding cb{0, params};
    const ComputeRWTextureBinding uav{0, output, 0, 0};
    const ComputeSamplerBinding samp{0, {TextureFilter::Linear, TextureAddress::Clamp,
        TextureAddress::Clamp, TextureAddress::Clamp}};
    ComputeDispatchDesc d{};
    d.debugName = name;
    d.shader = shader;
    d.recordInFrame = true;
    d.constantBuffers = &cb;
    d.constantCount = 1;
    d.uavTextures = &uav;
    d.uavTextureCount = 1;
    d.srvTextures = inputs;
    d.srvTextureCount = count;
    if (count)
    {
        d.samplers = &samp;
        d.samplerCount = 1;
    }
    d.groupCountX = (output->GetDesc().nWidth + 7u) / 8u;
    d.groupCountY = (output->GetDesc().nHeight + 7u) / 8u;
    d.groupCountZ = 1;
    return GRenderDevice->DispatchCompute(d);
}
} // namespace

void RegisterCloudCVars() { Settings(); }

void CloudBake::Prepare(IShaderAssetLibrary& assets, const ExtractedRenderScene& scene, PhysicalSky& sky,
    ViewTimings* timing)
{
    sky.SetCloudMap(nullptr);
    if (GRenderDevice && generation_ != GRenderDevice->GetDeviceGeneration())
    {
        *this = CloudBake{};
        generation_ = GRenderDevice->GetDeviceGeneration();
    }
    const auto* env = scene.environment;
    requested_ = env && env->clouds_.enabled;
    supported_ = GRenderDevice && GRenderDevice->GetCapabilities().compute;
    active_ = rebuilt_ = false;
    fallback_.clear();
    const auto& settings = Settings();
    const int quality = settings.quality.Get();
    if (!requested_ || !quality || !sky.Active() || !supported_)
    {
        if (requested_) fallback_ = !quality ? "disabled_by_quality" :
            !sky.Active() ? "physical_sky_inactive" : "compute_unavailable";
        requestedKey_ = publishedKey_ = {};
        map_.reset();
        candidate_.reset();
        noise_.reset();
        return;
    }

    const auto& c = env->clouds_;
    const auto& atm = env->atmosphere_;
    const uint32 w = settings.width.Get() ? uint32(settings.width.Get()) : (quality == 1 ? 1024u : 2048u);
    const uint32 view = settings.viewSteps.Get() ? uint32(settings.viewSteps.Get()) : (quality == 1 ? 32u : 48u);
    const uint32 shadow = settings.shadowSteps.Get() ? uint32(settings.shadowSteps.Get()) : (quality == 1 ? 4u : 6u);
    const Key key{env, sky.LightingRevision(), w, c.seed, view, shadow,
        {c.baseAltitudeM, c.topAltitudeM, c.extinctionPerM, c.coverage}};
    if (!(requestedKey_ == key))
    {
        requestedKey_ = key;
        ++input_;
    }
    if (!(atm.lightingAltitudeM < c.baseAltitudeM && c.baseAltitudeM < c.topAltitudeM &&
        c.topAltitudeM < 100000.0f && c.extinctionPerM >= 0.0f && c.extinctionPerM <= 100.0f &&
        c.coverage >= 0.0f && c.coverage <= 1.0f))
    {
        fallback_ = "invalid_cloud_layer";
        return;
    }
    if (c.extinctionPerM == 0 || c.coverage == 0)
    {
        publishedKey_ = {};
        published_ = input_;
        return;
    }
    if (map_ && publishedKey_ == key)
    {
        active_ = true;
        published_ = input_;
        sky.SetCloudMap(map_.get());
        return;
    }
    if (!LoadProgram(assets, "cloud-noise", noiseShader_) || !LoadProgram(assets, "cloud-bake", bakeShader_))
    {
        supported_ = false;
        fallback_ = "cloud_shader_unavailable";
        return;
    }
    if (!noise_ || noiseSeed_ != c.seed)
    {
        noise_ = CreateHalfMap(528, 528);
        noiseParams_ = Constants(std::array<uint32,4>{c.seed, 0, 0, 0});
        if (!noise_ || !noiseParams_ || !RunBake("CloudNoise", noiseShader_.get(), noiseParams_.get(), noise_.get()))
        {
            noise_.reset();
            fallback_ = "cloud_noise_failed";
            return;
        }
        noiseSeed_ = c.seed;
    }

    // Each edit writes a distinct candidate. Publish only after the complete dispatch.
    if (!candidate_ || candidate_->GetDesc().nWidth != w) candidate_ = CreateHalfMap(w, w/4);
    const auto& sun = scene.primaryLight;
    Vector3f L = sun.directionToLight;
    L.Normalize();
    const Vector3f E = sun.color * sun.intensity;
    struct alignas(16) Params
    {
        float dirAltitude[4], energyAerosol[4], layer[4];
        uint32 grid[4];
    };
    const Params p{{L.x,L.y,L.z,atm.lightingAltitudeM*0.001f},
        {E.x,E.y,E.z,atm.aerosolScale},
        {c.baseAltitudeM*0.001f,c.topAltitudeM*0.001f,c.extinctionPerM*1000.0f,c.coverage},
        {w,w/4,view,shadow}};
    bakeParams_ = Constants(p);
#if defined(USE_DX11)
    GRenderDevice->BindShaderTexture(ShaderStage::Pixel, 1, nullptr);
#endif
    const ComputeTextureBinding inputs[] = {
        {0, {noise_.get()}}, {1, {sky.Transmittance()}},
        {2, {sky.MultiScattering()}}, {3, {sky.ReferenceSky()}}};
    if (!candidate_ || !bakeParams_ || !ViewTimings::Measure(timing, ViewTimings::Cloud, [&] {
        return RunBake("CloudBake", bakeShader_.get(), bakeParams_.get(), candidate_.get(), inputs, 4);
    }))
    {
        fallback_ = "cloud_bake_failed";
        return;
    }
    map_.swap(candidate_);
    if (candidate_ && candidate_->GetDesc().nWidth != w) candidate_.reset();
    publishedKey_ = key;
    published_ = input_;
    ++count_;
    active_ = rebuilt_ = true;
    sky.SetCloudMap(map_.get());
}

nlohmann::json CloudBake::Stats() const
{
    return {{"requested", requested_}, {"supported", supported_}, {"active", active_},
        {"cloud_fallback", fallback_}, {"input_revision", input_}, {"published_revision", published_},
        {"cloud_rebuilt", rebuilt_}, {"bake_count", count_}, {"width", active_ ? publishedKey_.width : 0u},
        {"height", active_ ? publishedKey_.width/4 : 0u},
        {"view_steps", active_ ? publishedKey_.viewSteps : 0u},
        {"shadow_steps", active_ ? publishedKey_.shadowSteps : 0u}};
}
} // namespace Aurora
