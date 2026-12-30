#include "Core/stdheader.h"
#include "Render/Ocean/OceanWaves.h"

#include "Core/Profiler.h"
#include "Render/Ocean/OceanSpectrum.h"
#include "Render/RHI/Renderer.h"
#include "Scene/SceneComponents.h"
#include "Shader/ShaderAsset.h"

#include <array>
#include <cmath>

namespace Aurora
{
namespace
{
using namespace OceanSpectrum;

Sea ReadSea(const OceanComponent& ocean)
{
    auto s = Preset(ocean.preset_,ocean.seed_);
    s.wind.direction = ocean.directionDeg_;
    if (ocean.windHs_>0) s.wind.hs = ocean.windHs_;
    if (ocean.windTp_>0) s.wind.period = ocean.windTp_;
    if (ocean.windGamma_>0) s.wind.gamma = ocean.windGamma_;
    if (ocean.windSpread_>0) s.wind.spread = ocean.windSpread_;
    if (ocean.swellHs_>0) s.swell.hs = ocean.swellHs_;
    if (ocean.swellTp_>0) s.swell.period = ocean.swellTp_;
    if (ocean.swellGamma_>0) s.swell.gamma = ocean.swellGamma_;
    if (ocean.swellSpread_>0) s.swell.spread = ocean.swellSpread_;
    if (ocean.swellAngleDeg_>=-180) s.swell.direction = ocean.swellAngleDeg_;
    s.swell.direction += s.wind.direction;
    return s;
}

using Buffer = std::unique_ptr<GPUBuffer>;
using Image = std::unique_ptr<Texture>;
enum Stage { Transform, SurfaceField, Reduce, Breakers, StageCount };
constexpr const char* Programs[StageCount] = {"ocean-fft","ocean-surface","ocean-mips","ocean-foam"};

struct TransformParams
{
    unsigned n, bits, column;
    float time, chop, deltaK, mix, gain;
};
struct SurfaceParams
{
    unsigned n;
    float invTwoDx, threshold, amount;
    float windX, windY, pad0, pad1;
};
struct FoamParams
{
    float x, y, oldX, oldY;
    float windX, windY, dt, strength;
    float amount, side, waveSide, keep;
    float invHeight, life, speed, extent;
};
static_assert(sizeof(FoamParams)==64,"Foam compute constant layout");
static_assert(sizeof(TransformParams)==32 && sizeof(SurfaceParams)==32,"Ocean compute constant layout");

Image MakeImage(unsigned n, unsigned levels)
{
    Texture::Desc d{};
    d.nWidth = d.nHeight = n;
    d.nDepth = 1;
    d.nMipLevels = levels;
    d.nFormat = Surface::FMT_A16B16G16R16F;
    return GRenderDevice->CreateComputeTexture(d);
}

struct Field
{
    Image displacement;
    Image surface;
    Buffer modes, previous;
    double covariance = 0, previousVariance = 0;

};

bool Update(Buffer& buffer, const void* params)
{
    if (buffer) return GRenderDevice->UpdateBuffer(*buffer,params,32);
    buffer = GRenderDevice->CreateBuffer({32,0,GPUBufferUsage::Dynamic,GPU_BUFFER_BIND_CONSTANT},params);
    return buffer!=nullptr;
}

// The high-resolution history lives in the same undisplaced world coordinates as
// the FFT bands. A 16 m shift is an integer number of texels at either resolution.
constexpr float FoamExtent = 256.0f;
constexpr float AnchorStep = 16.0f;
float Anchor(float v) { return std::floor(v/AnchorStep+0.5f)*AnchorStep; }
constexpr double EpochPeriod = 256.0;
constexpr double BlendDuration = 1.5;
} // namespace

struct OceanWaves::State
{
    std::array<std::unique_ptr<GPUShaderObject>,StageCount> shaders;
    std::array<Field,3> fields;
    Buffer rows, columns, parameters;
    Image lastMip;
    Buffer foamParameters;
    std::array<Image,2> foamTiles;
    unsigned tile = 0;
    float centerX = 0, centerY = 0;
    std::uint64_t device = 0, updates = 0, builds = 0;
    unsigned n = 0, bits = 0, dispatches = 0, warmup = 0;
    Sea sea{};
    Spectrum spectrum;
    double time = 0, epoch = 0, blendStart = 0;
    float amplitude = 0, choppiness = 0, foam = 0, mix = 1;
    bool ready = false, history = false;

    bool Create(IShaderAssetLibrary& assets, bool performance, std::string& error)
    {
        n = performance ? 128 : 256;
        bits = performance ? 7 : 8;
        device = GRenderDevice->GetDeviceGeneration();
        for (unsigned i=0; i<StageCount; ++i)
        {
            auto asset = assets.Load(Programs[i],error);
            if (!asset || asset->compute.bytecode.empty()) return false;
            const auto& bytes = asset->compute.bytecode;
            shaders[i] = GRenderDevice->CreateShaderStage(ShaderStage::Compute,Programs[i],bytes.data(),bytes.size());
            if (!shaders[i])
            {
                error = std::string("Cannot create ocean stage ")+Programs[i];
                return false;
            }
        }
        // The transposed row/column scratch is reused across all domains.
        const GPUBufferDesc scratch{n*n*16,16,GPUBufferUsage::Default,
            GPU_BUFFER_BIND_SHADER_RESOURCE | GPU_BUFFER_BIND_UNORDERED_ACCESS,GPUBufferViewType::Structured,true};
        rows = GRenderDevice->CreateBuffer(scratch,nullptr);
        columns = GRenderDevice->CreateBuffer(scratch,nullptr);
        if (!rows || !columns) return false;
        if (performance)
        {
            lastMip = MakeImage(1,1);
            if (!lastMip) return false;
        }
        for (unsigned i=0; i<(performance ? 2u : 3u); ++i)
        {
            auto& f = fields[i];
            f.displacement = MakeImage(n,1);
            f.surface = MakeImage(n,bits+1);
            if (!f.displacement || !f.surface) return false;
        }
        // Two four-level reductions reach 2x2 (desktop) or 1x1 (performance).
        for (auto& texture : foamTiles)
        {
            texture = MakeImage(2*n,9);
            if (!texture) return false;
        }
        return true;
    }

    bool Upload(const Sea& value, double newTime, bool transition)
    {
        GA_PROFILE_SCOPE_CAT("OceanWaves::Spectrum",ProfileCategory::Render);
        auto next = Build(value,n==128);
        const double origin = std::floor(newTime/EpochPeriod)*EpochPeriod;
        AdvanceEpoch(next,origin);
        const GPUBufferDesc desc{n*n*16,16,GPUBufferUsage::Immutable,
            GPU_BUFFER_BIND_SHADER_RESOURCE,GPUBufferViewType::Structured};
        for (unsigned i=0; i<next.count; ++i)
        {
            auto& f = fields[i];
            f.previous.reset();
            f.covariance = f.previousVariance = 0;
            if (transition)
            {
                f.previous = std::move(f.modes);
                f.previousVariance = spectrum.bands[i].variance;
                for (unsigned j=0; j<n*n; ++j)
                {
                    const auto& a = next.bands[i].modes[j];
                    const auto& b = spectrum.bands[i].modes[j];
                    f.covariance += 2.0*(double(a.real)*b.real + double(a.imag)*b.imag);
                }
            }
            f.modes = GRenderDevice->CreateBuffer(desc,next.bands[i].modes.data());
            if (!f.modes) return false;
        }
        spectrum = std::move(next);
        sea = value;
        epoch = origin;
        ++builds;
        blendStart = transition ? time : newTime-BlendDuration;
        return true;
    }

    bool Dispatch(Stage stage, const char* name, ComputeDispatchDesc& d)
    {
        d.shader = shaders[stage].get();
        d.groupCountZ = 1;
        d.recordInFrame = true;
        d.debugName = name;
        ++dispatches;
        return GRenderDevice->DispatchCompute(d);
    }

    bool Fft(unsigned band, double instant, float chop)
    {
        auto& f = fields[band];
        const double weight = f.previous ? mix : 1.0;
        const double old = 1.0-weight;
        const double variance = spectrum.bands[band].variance;
        const double linearPower = old*f.previousVariance + weight*variance;
        const double mixedPower = old*old*f.previousVariance + weight*weight*variance +
            2.0*old*weight*f.covariance;
        // Interpolate energy rather than losing half of it at the midpoint
        // when wind and swell are rotated to uncorrelated directions.
        const double gain = mixedPower>1e-16 ? std::sqrt(linearPower/mixedPower) : 1;
        for (unsigned axis=0; axis<2; ++axis)
        {
            const TransformParams p{n,bits,axis,float(instant-epoch),chop,float(TwoPi/Lengths[band]),
                float(weight),amplitude*float(gain)};
            if (!Update(parameters,&p)) return false;
            const ComputeBufferBinding cb{0,parameters.get()};
            const ComputeBufferBinding reads[] = {
                {0,axis ? rows.get() : f.modes.get()},{1,f.previous ? f.previous.get() : f.modes.get()}};
            const ComputeRWBufferBinding write{0,axis ? columns.get() : rows.get()};
            ComputeDispatchDesc d{};
            d.constantBuffers=&cb; d.constantCount=1;
            d.srvBuffers=reads; d.srvBufferCount=2;
            d.uavBuffers=&write; d.uavBufferCount=1;
            d.groupCountX=n; d.groupCountY=1;
            if (!Dispatch(Transform,axis ? "OceanColumns" : "OceanRows",d)) return false;
        }
        return true;
    }

    double Strength() const { return std::clamp((sea.wind.hs*amplitude-0.24)/3.0,0.0,1.0); }

    bool Simulate(unsigned band, double instant)
    {
        auto& f = fields[band];
        const double sigma = amplitude*std::sqrt(spectrum.bands[band].slopeVariance);
        const double chop = std::min(choppiness*(band==2 ? 1.22 : 1.68),0.22/std::max(sigma,1e-6));
        if (!Fft(band,instant,float(chop))) return false;

        const double length = Lengths[band];
        const double heading = sea.wind.direction*TwoPi/360;
        const double strength = Strength();
        const SurfaceParams p{
            n,float(n/(2*length)),float((band==1 ? 0.315 : 0.37)-0.06*strength),
            float(foam*(band==1 ? 1.0 : (band==2 ? 0.48 : 0.80))),
            float(std::sin(heading)),float(std::cos(heading)),0,0};
        if (!Update(parameters,&p)) return false;
        const ComputeBufferBinding cb{0,parameters.get()}, field{0,columns.get()};
        const ComputeRWTextureBinding outputs[] = {
            {0,f.displacement.get(),0,0},{1,f.surface.get(),0,0}};
        ComputeDispatchDesc d{};
        d.constantBuffers=&cb; d.constantCount=1;
        d.srvBuffers=&field; d.srvBufferCount=1;
        d.uavTextures=outputs; d.uavTextureCount=2;
        d.groupCountX=d.groupCountY=n/8;
        return Dispatch(SurfaceField,"OceanSurface",d);
    }

    bool EvolveFoam(float x, float y, double elapsed, bool keep)
    {
        const double heading = sea.wind.direction*TwoPi/360;
        const double strength = Strength();
        const double sigma = amplitude*std::sqrt(spectrum.bands[1].variance);
        const FoamParams p{x,y,centerX,centerY,float(std::sin(heading)),float(std::cos(heading)),
            float(elapsed),float(strength),foam,float(n*2),float(n),keep ? 1.0f : 0.0f,
            float(1.0/std::max(0.08,sigma)),float(1.15+strength),float(0.18+0.42*strength),FoamExtent};
        if (!foamParameters)
            foamParameters = GRenderDevice->CreateBuffer({sizeof(p),0,GPUBufferUsage::Dynamic,
                GPU_BUFFER_BIND_CONSTANT},&p);
        else if (!GRenderDevice->UpdateBuffer(*foamParameters,&p,sizeof(p))) return false;
        if (!foamParameters) return false;
        const ComputeBufferBinding cb{0,foamParameters.get()};
        const ComputeTextureBinding reads[] = {
            {0,{fields[0].displacement.get(),0,0}}, {1,{fields[1].displacement.get(),0,0}},
            {2,{fields[spectrum.count-1].surface.get(),0,0}}, {3,{foamTiles[tile].get(),0,0}}};
        const ComputeRWTextureBinding output{0,foamTiles[1-tile].get(),0,0};
        const ComputeSamplerBinding filters[] = {
            {0,{TextureFilter::Linear,TextureAddress::Wrap,TextureAddress::Wrap,TextureAddress::Wrap}},
            {1,{TextureFilter::Linear,TextureAddress::Clamp,TextureAddress::Clamp,TextureAddress::Clamp}}};
        ComputeDispatchDesc d{};
        d.constantBuffers=&cb; d.constantCount=1;
        d.srvTextures=reads; d.srvTextureCount=4;
        d.uavTextures=&output; d.uavTextureCount=1;
        d.samplers=filters; d.samplerCount=2;
        d.groupCountX=d.groupCountY=2*n/8;
        if (!Dispatch(Breakers,"OceanWhitecaps",d)) return false;
        tile=1-tile;
        centerX=x;
        centerY=y;
        return true;
    }

    bool Mips(Texture* output, unsigned side, unsigned last, const char* name)
    {
        for (unsigned base : {0u,4u})
        {
            const ComputeTextureBinding input{0,{output,base,0}};
            ComputeRWTextureBinding levels[4]{};
            for (unsigned i=0; i<4; ++i)
            {
                const unsigned mip = base+i+1;
                levels[i] = mip<=last ? ComputeRWTextureBinding{i,output,mip,0}
                                     : ComputeRWTextureBinding{i,lastMip.get(),0,0};
            }
            ComputeDispatchDesc d{};
            d.srvTextures=&input; d.srvTextureCount=1;
            d.uavTextures=levels; d.uavTextureCount=4;
            d.groupCountX=d.groupCountY=std::max(1u,(side>>base)/16u);
            if (!Dispatch(Reduce,name,d)) return false;
        }
        return true;
    }

    bool Run(const OceanComponent& ocean, double instant, float x, float y)
    {
        dispatches = warmup = 0;
        const auto input = ReadSea(ocean);
        const bool changed = !(input==sea);
        if (ready && instant==time && !changed && amplitude==ocean.amplitude_ &&
            choppiness==ocean.choppiness_ && foam==ocean.foam_)
        {
            if (x==centerX && y==centerY) return true;
            // A paused camera move remaps the overlap without evolving it.
            return EvolveFoam(x,y,0,true) && Mips(foamTiles[tile].get(),2*n,8,"OceanFoamMips");
        }

        const bool continuous = ready && time<instant && instant-time<=0.5 && sea.seed==input.seed;
        const bool rebase = instant<epoch || instant>=epoch+EpochPeriod;
        if (!ready || changed || rebase)
            if (!Upload(input,instant,changed && continuous && !rebase)) return false;
        if (ready && instant<time) blendStart=instant-BlendDuration;
        const double fraction = std::clamp((instant-blendStart)/BlendDuration,0.0,1.0);
        mix = float(fraction*fraction*(3-2*fraction));
        amplitude=ocean.amplitude_;
        choppiness=ocean.choppiness_;
        foam=ocean.foam_;
        history=continuous;
        for (unsigned b=0; b<spectrum.count; ++b)
            if (mix>=1) fields[b].previous.reset();
        // Seek and restore without borrowing history from the previous scene.
        // Each warm-up step sees all domains evaluated at one physical instant.
        const unsigned prime = !continuous && foam>0 && amplitude>0 ? 3u : 0u;
        for (unsigned step=0; step<=prime; ++step)
        {
            const double t = instant-(prime-step)*0.2;
            for (unsigned b=0; b<spectrum.count; ++b)
                if (!Simulate(b,t)) return false;
            const double dt = prime ? 0.2 : (continuous ? instant-time : 0);
            if (!EvolveFoam(x,y,dt,continuous || step>0)) return false;
            if (step<prime) ++warmup;
        }
        for (unsigned b=0; b<spectrum.count; ++b)
            if (!Mips(fields[b].surface.get(),n,bits,"OceanSlopeMips")) return false;
        if (!Mips(foamTiles[tile].get(),2*n,8,"OceanFoamMips")) return false;
        time=instant;
        ++updates;
        ready=true;
        return true;
    }
};

OceanWaves::OceanWaves() = default;
OceanWaves::~OceanWaves() = default;
void OceanWaves::Reset() { state_.reset(); }

bool OceanWaves::Prepare(IShaderAssetLibrary& assets, const OceanComponent& ocean,
    bool performance, double time, std::string& error, float eyeX, float eyeY)
{
    GA_PROFILE_SCOPE_CAT("OceanWaves::Prepare",ProfileCategory::Render);
    error.clear();
    if (!GRenderDevice || !GRenderDevice->GetCapabilities().compute || !std::isfinite(time))
    {
        error = "Ocean requires compute support and a finite simulation time.";
        return false;
    }
    if (!state_ || state_->device!=GRenderDevice->GetDeviceGeneration() ||
        state_->n!=(performance ? 128u : 256u) || !state_->ready)
    {
        auto next=std::make_unique<State>();
        if (!next->Create(assets,performance,error))
        {
            if (error.empty()) error="Cannot create ocean buffers or RGBA16F fields.";
            return false;
        }
        state_=std::move(next);
    }
    if (!state_->Run(ocean,time,Anchor(eyeX),Anchor(eyeY)))
    {
        state_->ready=false;
        error="Ocean wave preparation failed at dispatch "+std::to_string(state_->dispatches);
        return false;
    }
    return true;
}

Texture* OceanWaves::Displacement(unsigned band) const
{
    if (!state_ || !state_->ready || band>=state_->spectrum.count) return nullptr;
    return state_->fields[band].displacement.get();
}
Texture* OceanWaves::Surface(unsigned band) const
{
    if (!state_ || !state_->ready || band>=state_->spectrum.count) return nullptr;
    return state_->fields[band].surface.get();
}

Texture* OceanWaves::Foam() const
{
    return state_ && state_->ready ? state_->foamTiles[state_->tile].get() : nullptr;
}

Vector4f OceanWaves::FoamWindow() const
{
    return Vector4f(state_->centerX,state_->centerY,1.0f/FoamExtent,1.0f/(2*state_->n));
}

nlohmann::json OceanWaves::Stats() const
{
    if (!state_ || !state_->ready) return {{"active",false}};
    const auto& s=*state_;
    auto bands=nlohmann::json::array();
    const double power=double(s.amplitude)*s.amplitude;
    for (unsigned i=0; i<s.spectrum.count; ++i)
    {
        const auto& b=s.spectrum.bands[i];
        bands.push_back({{"length_m",Lengths[i]},{"hm0_m",4*std::sqrt(b.variance*power)},
            {"slope_variance",b.slopeVariance*power},{"mean_k",b.meanK}});
    }
    const auto& w=s.sea.wind;
    const auto& l=s.sea.swell;
    return {{"active",true},{"resolution",s.n},{"bands",s.spectrum.count},{"updates",s.updates},
        {"spectrum_builds",s.builds},{"time",s.time},{"epoch",s.epoch},{"dispatches",s.dispatches},
        {"foam_resolution",2*s.n},{"foam_extent_m",FoamExtent},{"foam_center",{s.centerX,s.centerY}},
        {"foam_history",s.history},{"warmup_steps",s.warmup},{"transition",s.mix},
        {"target_hm0_m",std::hypot(w.hs,l.hs)*s.amplitude},{"hm0_m",4*std::sqrt(s.spectrum.variance*power)},
        {"slope_variance",s.spectrum.slopeVariance*power},{"wave_bands",std::move(bands)},
        {"wind_hs_m",w.hs*s.amplitude},{"wind_tp_s",w.period},{"wind_direction_deg",w.direction},
        {"swell_hs_m",l.hs*s.amplitude},{"swell_tp_s",l.period},{"swell_direction_deg",l.direction}};
}
} // namespace Aurora
