#include "Core/stdheader.h"
#include "Render/Environment/PhysicalSky.h"
#include "Render/Pipeline/ViewTimings.h"

#include "Core/CmdSystem.h"
#include "Core/Profiler.h"
#include "Render/Environment/AtmosphereLayout.h"
#include "Render/Common/FullscreenDraw.h"
#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Resource/Texture.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Aurora
{
namespace
{
struct Quality
{
    CVar<bool> enabled{"r.Atmosphere.Enabled", true, CVarFlags::Engine,
        "Allow physical sky rendering for scenes requesting it."};
    CVar<int> level{"r.Atmosphere.Quality", 1, CVarFlags::Engine, {0,1},
        "Physical atmosphere, aerial perspective and sky lighting quality. 0 low, 1 standard."};
    CVar<int> width{"r.Atmosphere.SkyWidth", 0, CVarFlags::Engine,
        [](const int& n) { return n == 0 || (n >= 32 && n <= 1024 && n % 16 == 0); },
        "Sky-view LUT width (32..1024, multiple of 16). 0 follows the quality preset."};
    CVar<int> slices{"r.Atmosphere.AerialSlices", 0, CVarFlags::Engine,
        [](const int& n) { return n >= 0 && n <= 64 && n % 16 == 0; },
        "Aerial volume depth and width (16..64, multiple of 16). 0 follows the quality preset."};
    CVar<int> viewSteps{"r.Atmosphere.ViewSteps", 48, CVarFlags::Engine, {1,128},
        "Integration steps for sky view and lighting reference rays."};
    CVar<int> aerialSteps{"r.Atmosphere.AerialSteps", 12, CVarFlags::Engine, {1,64},
        "Integration steps for each aerial perspective voxel."};
    CVar<int> specularSamples{"r.Atmosphere.SpecularSamples", 128, CVarFlags::Engine, {1,256},
        "GGX samples per filtered sky texel."};
};

Quality& Settings()
{
    static Quality vars;
    return vars;
}

constexpr SamplerDesc Clamp{TextureFilter::Linear,TextureAddress::Clamp,TextureAddress::Clamp,TextureAddress::Clamp};
constexpr SamplerDesc Wrap{TextureFilter::Linear,TextureAddress::Wrap,TextureAddress::Clamp,TextureAddress::Clamp};

struct Params
{
    Vector4f sun, energy, albedo;
    Vector4f right, up, forward, grid, samples;
};
static_assert(sizeof(Params) == 8*16, "atmosphere-compute.hlsli layout");

bool Same(const Vector4f& a, const Vector4f& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}

Params Inputs(const ExtractedRenderScene& frame, const AtmosphereLayout& grid)
{
    const auto& env = frame.environment->atmosphere_;
    const auto& sun = frame.primaryLight;
    const auto& camera = frame.camera;
    auto l = sun.directionToLight;
    l.Normalize();
    const auto rgb = sun.color * sun.intensity;
    const float h = std::clamp((camera.eye.z - env.seaLevelM)*0.001f,0.0f,99.99f);
    const float ref = std::clamp(env.lightingAltitudeM*0.001f,0.0f,99.99f);
    const float tx = 1.0f / camera.proj._11;
    const float ty = 1.0f / camera.proj._22;
    const float farKm = AtmosphereLayout::FarCorner(camera.farPlane,tx,ty)*0.001f;
    const auto& v = camera.view;
    // Use the same axes as GetClipToSkyMatrix, even at a camera pole.
    return {
        {l.x,l.y,l.z,env.aerosolScale},
        {(std::max)(0.0f,rgb.x),(std::max)(0.0f,rgb.y),(std::max)(0.0f,rgb.z),h},
        {env.groundAlbedo.x,env.groundAlbedo.y,env.groundAlbedo.z,ref},
        {v._11,v._21,v._31,tx}, {v._12,v._22,v._32,ty}, {-v._13,-v._23,-v._33,farKm},
        {float(grid.width),float(grid.height),float(grid.slices),float(grid.edge)},
        {float(Settings().viewSteps.Get()),float(Settings().aerialSteps.Get()),float(Settings().specularSamples.Get()),0}
    };
}

enum Stage { TransmittanceLut, MultipleLut, ViewLut, LightingLut, AerialLut, StageCount };
constexpr const char* Shaders[] = {"atmosphere-transmittance","atmosphere-multiple",
    "atmosphere-view","atmosphere-lighting","atmosphere-aerial"};

struct Programs
{
    FullscreenTriangle triangle;
    FullscreenProgram background;
    std::array<std::unique_ptr<GPUShaderObject>, StageCount> stages;
    // Separate buffers for the camera view and lighting-reference view.
    std::array<std::unique_ptr<GPUBuffer>, StageCount+1> parameters;

    bool Create(IShaderAssetLibrary& assets, std::string& error)
    {
        if (!triangle.Create(error) || !background.Create(assets,"physical-sky",triangle,error))
            return false;
        for (unsigned i=0; i<StageCount; ++i)
        {
            auto asset = assets.Load(Shaders[i],error);
            if (!asset || asset->compute.bytecode.empty())
                return false;
            const auto& bytes = asset->compute.bytecode;
            stages[i] = GRenderDevice->CreateShaderStage(ShaderStage::Compute,asset->id,bytes.data(),bytes.size());
            if (!stages[i])
            {
                error = std::string("Failed to create ")+Shaders[i];
                return false;
            }
        }
        return true;
    }
};

using Image = std::shared_ptr<Texture>;
Image MakeImage(unsigned width, unsigned height)
{
    Texture::Desc desc{};
    desc.nWidth = width;
    desc.nHeight = height;
    desc.nDepth = desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_A16B16G16R16F;
    return GRenderDevice->CreateComputeTexture(desc);
}

struct Tables
{
    Image trans, multi, reference, sky, lighting, aerial;
};

bool Dispatch(Programs& programs, Stage stage, const char* name, const Params& params,
    Texture* output, unsigned x, unsigned y, unsigned z, Texture* t0 = nullptr, Texture* t1 = nullptr)
{
    auto& buffer = programs.parameters[stage == ViewLut && params.energy.w != params.albedo.w ? StageCount : stage];
    if (!buffer)
    {
        const GPUBufferDesc constant{sizeof(Params),0,GPUBufferUsage::Dynamic,GPU_BUFFER_BIND_CONSTANT};
        buffer = GRenderDevice->CreateBuffer(constant,&params);
        if (!buffer) return false;
    }
    else if (!GRenderDevice->UpdateBuffer(*buffer,&params,sizeof(Params))) return false;
    const ComputeBufferBinding cb{0,buffer.get()};
    const ComputeTextureBinding reads[] = {{0,{t0,TextureView::kAllMips,0}},{1,{t1,TextureView::kAllMips,0}}};
    const ComputeRWTextureBinding write{0,output,0,0};
    const ComputeSamplerBinding samplers[] = {{0,Clamp},{1,Wrap}};
    ComputeDispatchDesc desc{};
    desc.shader = programs.stages[stage].get();
    desc.groupCountX = x;
    desc.groupCountY = y;
    desc.groupCountZ = z;
    desc.constantBuffers = &cb;
    desc.constantCount = 1;
    desc.srvTextures = reads;
    desc.srvTextureCount = t1 ? 2u : (t0 ? 1u : 0u);
    desc.uavTextures = &write;
    desc.uavTextureCount = 1;
    desc.samplers = samplers;
    desc.samplerCount = stage == LightingLut ? 2u : (t0 ? 1u : 0u);
    desc.recordInFrame = true;
    desc.debugName = name;
    return GRenderDevice->DispatchCompute(desc);
}

unsigned Groups(unsigned n) { return (n+7)/8; }
} // namespace

struct PhysicalSky::State
{
    std::unique_ptr<Programs> programs;
    Tables tables;
    Image nextSky, nextAerial;
    unsigned cameraAllocations = 0;

    // Each camera table alternates between two ordinary sampled/storage
    // images. A failed request never overwrites the published texture.
    Image Candidate(Image& pool, unsigned w, unsigned h)
    {
        if (!pool || pool->GetDesc().nWidth != w || pool->GetDesc().nHeight != h)
        {
            pool = MakeImage(w,h);
            if (pool) ++cameraAllocations;
        }
        return pool;
    }

    Texture* clouds = nullptr;
    Params key{};
    NodeId sunId = InvalidNodeId;
    Vector3f eye = Vector3f::ZERO;
    std::uint64_t device = 0, input = 0, published = 0, lightingRevision = 0;
    bool active = false, supported = false, requested = false;
    bool lightingDirty = false, skyDirty = false, aerialDirty = false;
    AtmosphereLayout layout;
    std::string fallback;

    bool Update(const ExtractedRenderScene& scene, const Params& p, std::string& error, ViewTimings* timing)
    {
        // Only new images are written. Vulkan keeps the submitted native image
        // and buffer objects alive until the corresponding frame fence signals.
        const bool reset = !tables.trans;
        const bool transDirty = reset || key.sun.w != p.sun.w;
        const bool multiDirty = transDirty || key.albedo.x != p.albedo.x ||
            key.albedo.y != p.albedo.y || key.albedo.z != p.albedo.z;
        lightingDirty = multiDirty || sunId != scene.lighting.sunId || !Same(key.sun,p.sun) ||
            key.energy.x != p.energy.x || key.energy.y != p.energy.y || key.energy.z != p.energy.z ||
            key.albedo.w != p.albedo.w || key.grid.x != p.grid.x || key.grid.w != p.grid.w ||
            key.samples.x != p.samples.x || key.samples.z != p.samples.z;
        skyDirty = lightingDirty || key.energy.w != p.energy.w;
        aerialDirty = skyDirty || key.grid.z != p.grid.z || key.samples.y != p.samples.y ||
            !Same(key.right,p.right) || !Same(key.up,p.up) ||
            !Same(key.forward,p.forward) || eye.x != scene.camera.eye.x || eye.y != scene.camera.eye.y;
        if (!aerialDirty) return true;
        ++input;
        const auto& g = layout;
        Tables next = tables;
        if (transDirty) next.trans = MakeImage(256,64);
        if (multiDirty) next.multi = MakeImage(32,32);
        if (lightingDirty)
        {
            next.reference = MakeImage(g.width,g.height);
            next.lighting = MakeImage(g.AtlasWidth(),g.AtlasHeight());
        }
        if (skyDirty) next.sky = p.energy.w == p.albedo.w ? next.reference :
            Candidate(nextSky,g.width,g.height);
        next.aerial = Candidate(nextAerial,g.AerialWidth(),g.AerialHeight());
        if (!next.trans || !next.multi || !next.reference || !next.lighting || !next.sky || !next.aerial)
        {
            error = "Cannot allocate physical atmosphere RGBA16F images.";
            return false;
        }

#if defined(USE_DX11)
        // A conditional pass (e.g. show_sky=false) can leave an old PS SRV
        // installed. Unbind those slots before reusing any pooled UAV.
        GRenderDevice->BindShaderTexture(ShaderStage::Pixel,0,nullptr);
        GRenderDevice->BindShaderTexture(ShaderStage::Pixel,15,nullptr);
#endif
        auto* t = next.trans.get();
        auto* m = next.multi.get();
        auto* ref = next.reference.get();
        Params fixed = p;
        fixed.energy.w = p.albedo.w;
        if ((transDirty && !Dispatch(*programs,TransmittanceLut,"Transmittance",p,t,32,8,1)) ||
            (multiDirty && !Dispatch(*programs,MultipleLut,"MultiScattering",p,m,32,32,1,t)) ||
            (lightingDirty && !Dispatch(*programs,ViewLut,"SkyReference",fixed,ref,Groups(g.width),Groups(g.height),1,t,m)) ||
            (lightingDirty && !ViewTimings::Measure(timing, ViewTimings::SkyLighting, [&] {
                return Dispatch(*programs,LightingLut,"SkyLighting",fixed,next.lighting.get(),
                    10+(g.FilterTexels()+63)/64,1,1,ref,t);
            })) ||
            (skyDirty && next.sky != next.reference && !Dispatch(*programs,ViewLut,"SkyView",p,next.sky.get(),
                Groups(g.width),Groups(g.height),1,t,m)) ||
            !Dispatch(*programs,AerialLut,"AerialPerspective",p,next.aerial.get(),
                Groups(g.TileWidth()),Groups(g.TileHeight()),g.slices,t,m))
        {
            error = "Incomplete physical sky compute submission.";
            return false;
        }
        key = p;
        eye = scene.camera.eye;
        sunId = scene.lighting.sunId;
        if (skyDirty && next.sky != next.reference)
        {
            // The exact-reference shortcut shares its texture with lighting.
            // Never recycle this alias as a camera writable target.
            nextSky = tables.sky != tables.reference ? tables.sky : nullptr;
        }
        nextAerial = tables.aerial;
        tables = std::move(next);
        published = input;
        if (lightingDirty) ++lightingRevision;
        return true;
    }
};

void RegisterAtmosphereCVars() { Settings(); }

PhysicalSky::PhysicalSky() : state_(std::make_unique<State>()) { Settings(); }
PhysicalSky::~PhysicalSky() = default;

void PhysicalSky::Invalidate()
{
    state_->tables = {};
    state_->nextSky.reset();
    state_->nextAerial.reset();
    state_->active = false;
    state_->clouds = nullptr;
}

bool PhysicalSky::Prepare(IShaderAssetLibrary& assets, const ExtractedRenderScene& scene, bool eligible,
    std::string& error, ViewTimings* timing)
{
    GA_PROFILE_SCOPE_CAT("PhysicalSky::Prepare",ProfileCategory::Render);
    auto& s = *state_;
    s.clouds = nullptr;
    s.active = s.skyDirty = s.aerialDirty = s.lightingDirty = false;
    s.requested = scene.environment && scene.environment->mode_ == SceneEnvironmentMode::PhysicalSky;
    s.supported = GRenderDevice && GRenderDevice->GetCapabilities().compute &&
        assets.Contains("physical-sky") && assets.Contains(Shaders[LightingLut]);
    s.fallback.clear();
    if (!s.requested)
    {
        Invalidate();
        return true;
    }
    if (!Settings().enabled.Get()) s.fallback = "disabled";
    else if (!eligible) s.fallback = "unsupported_view";
    else if (!scene.hasPrimaryLight || scene.primaryLight.type != LightType::Directional ||
             scene.lighting.sunId == InvalidNodeId || scene.primaryLight.directionToLight.LengthSQ() < 1e-8f)
        s.fallback = "invalid_sun";
    else if (!s.supported) s.fallback = "unsupported_device_or_shader";
    else if (std::abs(scene.camera.proj._44)>1e-6f || scene.camera.proj._11 <= 0 ||
             scene.camera.proj._22 <= 0 || scene.camera.farPlane <= 0)
        s.fallback = "non_perspective_view";
    if (!s.fallback.empty()) return true;

    if (s.device != GRenderDevice->GetDeviceGeneration())
    {
        Invalidate();
        s.programs.reset();
        s.device = GRenderDevice->GetDeviceGeneration();
    }
    if (!s.programs)
    {
        auto programs = std::make_unique<Programs>();
        if (!programs->Create(assets,s.fallback))
        {
            s.supported = false;
            if (s.fallback.empty()) s.fallback = "missing_atmosphere_shader";
            return true;
        }
        s.programs = std::move(programs);
    }
    s.layout = AtmosphereLayout(Settings().level.Get()==0,
        unsigned(Settings().width.Get()), unsigned(Settings().slices.Get()));
    if (!s.Update(scene,Inputs(scene,s.layout),error,timing))
    {
        if (s.tables.trans) return false;
        s.supported = false;
        s.fallback = std::move(error);
        error.clear();
        return true;
    }
    s.active = true;
    return true;
}

bool PhysicalSky::Active() const { return state_->active; }
const AtmosphereLayout& PhysicalSky::Layout() const { return state_->layout; }
Texture* PhysicalSky::Transmittance() const { return Active() ? state_->tables.trans.get() : nullptr; }
Texture* PhysicalSky::MultiScattering() const { return Active() ? state_->tables.multi.get() : nullptr; }
Texture* PhysicalSky::ReferenceSky() const { return Active() ? state_->tables.reference.get() : nullptr; }
Texture* PhysicalSky::SkyView() const { return Active() ? state_->tables.sky.get() : nullptr; }
Texture* PhysicalSky::EnvironmentAtlas() const { return Active() ? state_->tables.lighting.get() : nullptr; }
Texture* PhysicalSky::Aerial() const { return Active() ? state_->tables.aerial.get() : nullptr; }
std::uint64_t PhysicalSky::LightingRevision() const { return state_->lightingRevision; }
void PhysicalSky::SetCloudMap(Texture* map) { state_->clouds = map; }

bool PhysicalSky::Draw(const Matrix4f& clipToSky, std::string& error)
{
    auto& s = *state_;
    auto& bg = s.programs->background;
    const auto& p = bg.program;
    const auto& k = s.key;
    const auto texture = [&](const char* name, Texture* t) {
        return bg.material.SetTexture(p.FindShaderResource(ShaderValueType::Texture2D,name),t);
    };
    const auto sampler = [&](const char* name, const SamplerDesc& desc) {
        return bg.material.SetSampler(p.FindShaderResource(ShaderValueType::Sampler,name),&desc);
    };
    if (!bg.view.Set(p.Find(ShaderScope::View,"ClipToSky"),clipToSky) ||
        !bg.view.Set(p.Find(ShaderScope::View,"PhysicalSun"),Vector4f(k.sun.x,k.sun.y,k.sun.z,k.energy.w)) ||
        !bg.view.Set(p.Find(ShaderScope::View,"PhysicalEnergy"),Vector4f(k.energy.x,k.energy.y,k.energy.z,s.clouds ? 1.f:0.f)) ||
        !texture("SkyView",SkyView()) || !texture("CloudMap",s.clouds ? s.clouds : SkyView()) ||
        !texture("Transmission",Transmittance()) || !sampler("SkySampler",Wrap) ||
        !sampler("LinearClamp",Clamp) || !bg.Draw(s.programs->triangle))
    {
        error = "Physical sky background binding or draw failed.";
        return false;
    }
    return true;
}

bool PhysicalSky::Bind(const PhysicalSky* sky, Texture* fallback, const ShaderProgram& program,
    ShaderProgram::Parameters& view, ShaderProgram::Parameters& material, std::string& error)
{
    const auto grid = program.Find(ShaderScope::View,"AtmosphereGrid");
    if (!grid) return true;
    const bool active = sky && sky->Active();
    const auto bind = [&](const char* name, Texture* t) {
        const auto r = program.FindShaderResource(ShaderValueType::Texture2D,name);
        return !r || material.SetTexture(r,t);
    };
    bool ok = bind("SkyLightingAtlas",active ? sky->EnvironmentAtlas() : fallback) &&
        bind("AerialAtlas",active ? sky->Aerial() : fallback);
    if (active)
    {
        const auto& g = sky->state_->layout;
        const auto& k = sky->state_->key;
        const auto axis = [&](const char* name, const Vector4f& a) {
            const auto field = program.Find(ShaderScope::View,name);
            return !field || view.Set(field,Vector4f(a.x,a.y,a.z,1.0f/a.w));
        };
        ok = ok && view.Set(grid,Vector4f(float(g.edge),float(g.levels-1),float(g.slices),0.001f/k.forward.w)) &&
            axis("AtmosphereRight",k.right) && axis("AtmosphereUp",k.up) && axis("AtmosphereForward",k.forward);
    }
    else ok = ok && view.Set(grid,Vector4f(0,0,0,0));
    if (!ok) error = "Cannot bind the atmosphere or sky lighting tables.";
    return ok;
}

nlohmann::json PhysicalSky::Stats() const
{
    const auto& s = *state_;
    const auto& g = s.layout;
    return {{"requested",s.requested},{"supported",s.supported},{"active",s.active},{"fallback",s.fallback},
        {"input_revision",s.input},{"published_revision",s.published},{"lighting_revision",s.lightingRevision},
        {"environment_rebuilt",s.active && s.lightingDirty},{"lighting_rebuilt",s.active && s.lightingDirty},
        {"sky_rebuilt",s.active && s.skyDirty},{"aerial_rebuilt",s.active && s.aerialDirty},
        {"sky_size",{g.width,g.height}},{"aerial_size",{g.slices,g.slices*9/16,g.slices}},
        {"camera_texture_allocations",s.cameraAllocations},
        {"mip_count",g.levels},{"cube_edge",g.edge},{"specular_samples",s.active ? unsigned(s.key.samples.z) : 0u},
        {"view_steps",s.active ? unsigned(s.key.samples.x) : 0u},
        {"aerial_steps",s.active ? unsigned(s.key.samples.y) : 0u}};
}
} // namespace Aurora
