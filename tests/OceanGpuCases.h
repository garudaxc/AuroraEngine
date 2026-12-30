#pragma once

#include "Render/Ocean/OceanSpectrum.h"
#include "Render/Ocean/OceanWaves.h"
#include "Render/RHI/Renderer.h"
#include "Render/RHI/RhiDebug.h"
#include "Scene/SceneComponents.h"

#include <array>
#include <cmath>
#include <iostream>
#include <vector>

namespace OceanGpuCases
{
using namespace Aurora;

inline bool Fail(const std::string& message)
{
    std::cerr << "OceanGpuCases: " << message << '\n';
    return false;
}

// Evaluate travelling waves directly, without using the GPU's mirrored
// coefficient lookup, packed complex transforms or bit reversal.
inline double Height(const OceanSpectrum::Band& band, unsigned n, unsigned x, unsigned y, double t)
{
    double h=0;
    for (unsigned j=0; j<n; ++j)
    for (unsigned i=0; i<n; ++i)
    {
        const auto& a=band.modes[j*n+i];
        const double phase=OceanSpectrum::TwoPi*(i*x+j*y)/n-a.omega*t;
        h+=2*(a.real*std::cos(phase)-a.imag*std::sin(phase));
    }
    return h;
}

struct FoamMap
{
    unsigned side = 0;
    std::vector<std::uint16_t> pixels;
    double fresh = 0, residual = 0, detached = 0;

    bool Read(const OceanWaves& waves, bool performance)
    {
        side = performance ? 256u : 512u;
        auto* texture = waves.Foam();
        if (!texture) return Fail("No ocean foam texture.");
        const auto& d = texture->GetDesc();
        if (d.nWidth!=side || d.nHeight!=side || d.nFormat!=Surface::FMT_A16B16G16R16F ||
            d.nMipLevels<8 || d.nMipLevels>(performance ? 9u : 10u))
            return Fail("Incorrect world foam size, format or mip count.");
        pixels.resize(side*side*4);
        if (!GRenderDevice->ReadTexture2D(*texture,pixels.data(),pixels.size()*sizeof(std::uint16_t)))
            return Fail("Cannot read foam.");
        fresh = residual = detached = 0;
        for (unsigned i=0; i<side*side; ++i)
        {
            const double a=HalfToFloat(pixels[4*i]), r=HalfToFloat(pixels[4*i+1]);
            if (!(a>=0 && a<=1 && r>=0 && r<=1 &&
                std::isfinite(HalfToFloat(pixels[4*i+2])) && std::isfinite(HalfToFloat(pixels[4*i+3]))))
                return Fail("Invalid whitecap, residual or drift.");
            fresh += a;
            residual += r;
            // Require visible residual away from the active crest, not just
            // deviations in low-amplitude tails of the same signal.
            if (r>0.01 && a<0.25*r) detached += r;
        }
        fresh /= side*side;
        residual /= side*side;
        detached /= side*side;

        // A partial pyramid can terminate at 2x2 or 4x4. Its mean should
        // still carry both coverages, including after disabling foam.
        const unsigned level=d.nMipLevels-1, width=side>>level;
        std::vector<std::uint16_t> mip(width*width*4);
        if (!GRenderDevice->ReadTextureMip(*texture,level,mip.data(),mip.size()*sizeof(std::uint16_t)))
            return Fail("Cannot read the last foam mip.");
        for (unsigned c=0; c<2; ++c)
        {
            double sum=0;
            for (unsigned i=0; i<width*width; ++i)
                sum+=HalfToFloat(mip[4*i+c]);
            const double expected=c ? residual : fresh;
            if (!(std::abs(sum/(width*width)-expected)<=0.01*expected+0.000005))
                return Fail("Foam coverage lost during mip reduction.");
        }
        return true;
    }
};

inline bool CheckFoamHistory(IShaderAssetLibrary& assets, OceanWaves& waves, OceanComponent& ocean,
    bool performance, double instant, double calm)
{
    std::string error;
    auto prepare = [&](double t, float x=0, float y=0)
    {
        return (waves.Prepare(assets,ocean,performance,t,error,x,y) && GRenderDevice->FinishFrame())
            || Fail("Foam preparation failed. "+error);
    };
    if (!prepare(instant+1.0/60) || waves.Stats().at("foam_history")!=true)
        return Fail("The next simulation tick did not use the previous foam.");

    // Give the last (strong wind) preset time to leave a trail before
    // comparing it with the calm sea. No particular crest location is fixed.
    for (unsigned i=1; i<=8; ++i)
        if (!prepare(instant+i/16.0)) return false;
    const double now=instant+0.5;
    FoamMap storm, other;
    if (!storm.Read(waves,performance)) return false;
    std::cout << "Ocean foam " << storm.side << " calm " << calm << ", strong fresh " << storm.fresh
              << ", residual " << storm.residual << ", detached " << storm.detached << '\n';
    if (!(calm<0.01 && storm.fresh>0.00001 && storm.fresh+storm.residual>calm*4))
        return Fail("Insufficient wind response in world foam.");
    if (!(storm.detached>0.001*storm.residual))
        return Fail("No residual foam separated from the active crests.");

    const auto tick=waves.Stats().at("updates");
    auto* texture=waves.Foam();
    if (!prepare(now) || waves.Stats().at("updates")!=tick || waves.Foam()!=texture ||
        !other.Read(waves,performance) || storm.pixels!=other.pixels)
        return Fail("Paused preparation did not reuse the foam map.");

    // Shift across whole snap cells without advancing time. A new pixel
    // (x,y) maps to old (x+32m,y-16m). Only compare their shared footprint.
    if (!prepare(now,32,-16) || !other.Read(waves,performance)) return false;
    const unsigned n=storm.side, dx=n*32/256, dy=n*16/256;
    std::array<double,2> sum{}, difference{};
    for (unsigned y=dy; y<n; ++y)
    for (unsigned x=0; x<n-dx; ++x)
    for (unsigned c=0; c<2; ++c)
    {
        const double before=HalfToFloat(storm.pixels[4*((y-dy)*n+x+dx)+c]);
        const double after=HalfToFloat(other.pixels[4*(y*n+x)+c]);
        sum[c]+=before;
        difference[c]+=std::abs(after-before);
    }
    for (unsigned c=0; c<2; ++c)
        if (!(sum[c]>0 && difference[c]<=0.002*sum[c]))
            return Fail("Paused camera shift moved or aged overlapping foam channel "+std::to_string(c));

    if (!prepare(instant) || waves.Stats().at("foam_history")!=false || waves.Stats().at("warmup_steps")==0 ||
        !other.Read(waves,performance) || other.fresh==0 || other.residual==0)
        return Fail("Rewind failed to reconstruct foam.");
    ocean.foam_=0;
    if (!prepare(instant) || !other.Read(waves,performance) || other.fresh!=0 || other.residual!=0)
        return Fail("Disabling foam while paused retained visible whitecaps or trails.");
    return true;
}

inline bool Check(IShaderAssetLibrary& assets)
{
    std::string error;
    OceanComponent ocean;
    OceanWaves waves;
    constexpr double instant=2.25;
    double calm=0;
    for (bool performance : {false,true})
    for (int preset : {0,1,2,3})
    {
        ocean.preset_=preset;
        ocean.foam_=1;
        if (!waves.Prepare(assets,ocean,performance,instant,error) || !GRenderDevice->FinishFrame())
            return Fail("Wave preparation failed. "+error);
        const auto sea=OceanSpectrum::Preset(preset,ocean.seed_);
        const auto reference=OceanSpectrum::Build(sea,performance);
        const unsigned n=reference.side;
        double variance=0,foam=0;
        for (unsigned b=0; b<reference.count; ++b)
        {
            auto* positions=waves.Displacement(b);
            auto* slopes=waves.Surface(b);
            std::vector<std::uint16_t> d(n*n*4), s(n*n*4);
            std::array<std::uint16_t,4> mean{};
            if (!positions || !slopes || slopes->GetDesc().nWidth!=n ||
                !GRenderDevice->ReadTexture2D(*positions,d.data(),d.size()*2) ||
                !GRenderDevice->ReadTexture2D(*slopes,s.data(),s.size()*2) ||
                !GRenderDevice->ReadTextureMip(*slopes,slopes->GetDesc().nMipLevels-1,mean.data(),sizeof(mean)))
                return Fail("Cannot read displacement, surface or last mip.");
            for (const auto& xy : {std::array<unsigned,2>{0,0},{7,41},{22,3}})
            {
                const auto x=xy[0],y=xy[1];
                const auto expected=Height(reference.bands[b],n,x,y,instant);
                const double h=HalfToFloat(d[4*(y*n+x)+2]);
                if (!(std::abs(h-expected)<0.003))
                    return Fail("Inverse FFT differs from direct CPU wave summation in band "+std::to_string(b));
            }
            double coverage=0,secondMoment=0;
            for (unsigned i=0; i<n*n; ++i)
            {
                const double h=HalfToFloat(d[4*i+2]);
                const double x=HalfToFloat(s[4*i]), y=HalfToFloat(s[4*i+1]);
                const double f=HalfToFloat(s[4*i+2]), m=HalfToFloat(s[4*i+3]);
                if (!(std::isfinite(h) && std::isfinite(HalfToFloat(d[4*i+3])) &&
                    f>=0 && f<=1 && std::abs(m-x*x-y*y)<0.004*(1+m)))
                    return Fail("Invalid displacement, foam or slope moment.");
                variance+=h*h/(n*n);
                coverage+=f/(n*n);
                secondMoment+=m/(n*n);
            }
            if (!(std::abs(HalfToFloat(mean[2])-coverage)<0.0005 &&
                std::abs(HalfToFloat(mean[3])-secondMoment)<0.0005))
                return Fail("Slope moment or coverage lost during mip reduction.");
            foam+=coverage;
        }
        const double height=4*std::sqrt(variance);
        std::cout << "Ocean " << n << " preset " << preset << " measured Hm0 " << height
                  << " m, summed mean band whitecaps " << foam << '\n';
        if (std::abs(height-std::hypot(sea.wind.hs,sea.swell.hs))>0.05 ||
            !(foam<0.6 && (preset<2 ? foam<0.02 : foam>0.00001)))
            return Fail("Wrong wave energy or whitecap response.");
        const auto tick=waves.Stats().at("updates");
        if (!waves.Prepare(assets,ocean,performance,instant,error) || waves.Stats().at("updates")!=tick)
            return Fail("Paused preparation advanced wave history.");
        if (preset==0)
        {
            FoamMap breeze;
            if (!breeze.Read(waves,performance)) return false;
            calm=breeze.fresh+breeze.residual;
        }
        if (preset==3 && !CheckFoamHistory(assets,waves,ocean,performance,instant,calm))
            return false;
    }
    return true;
}
} // namespace OceanGpuCases
