#include "Render/Ocean/OceanSpectrum.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <vector>

namespace
{
using namespace Aurora::OceanSpectrum;
using Complex = std::complex<double>;
int failures = 0;

void Check(bool ok, const char* message)
{
    if (ok) return;
    ++failures;
    std::fprintf(stderr,"OceanTests: %s\n",message);
}

// Reference for the shader's bit-reversed, positive-sign inverse transform.
// No factor of 1/N is applied to coefficients that already represent metres.
void Transform(std::vector<Complex>& grid, unsigned n)
{
    std::vector<Complex> output(n*n);
    for (unsigned axis=0; axis<2; ++axis)
    {
        for (unsigned row=0; row<n; ++row)
        {
            auto* wave = grid.data()+row*n;
            unsigned j = 0;
            for (unsigned i=1; i<n; ++i)
            {
                unsigned bit = n/2;
                for (; j&bit; bit>>=1) j ^= bit;
                j ^= bit;
                if (i<j) std::swap(wave[i],wave[j]);
            }
            for (unsigned size=1; size<n; size*=2)
            for (unsigned lane=0; lane<n/2; ++lane)
            {
                const auto sub = lane&(size-1), i = 2*(lane-sub)+sub;
                const auto a = wave[i], b = wave[i+size]*std::polar(1.0,TwoPi*sub/(2*size));
                wave[i]=a+b;
                wave[i+size]=a-b;
            }
            for (unsigned i=0; i<n; ++i) output[i*n+row]=wave[i];
        }
        grid.swap(output);
    }
}

void Reference()
{
    constexpr unsigned n=8;
    std::vector<Complex> h(n*n), packed(n*n);
    const auto seed = std::polar(0.7,-0.6);
    h[n+2] = seed;
    h[7*n+6] = std::conj(seed);
    packed[n+2] = seed*(1-2/std::sqrt(5.0));
    packed[7*n+6] = std::conj(seed)*(1+2/std::sqrt(5.0));
    Transform(packed,n);
    for (unsigned y=0; y<n; ++y)
    for (unsigned x=0; x<n; ++x)
    {
        Complex direct{};
        for (unsigned j=0; j<n; ++j)
        for (unsigned i=0; i<n; ++i)
            direct+=h[j*n+i]*std::polar(1.0,TwoPi*(i*x+j*y)/n);
        const auto result = packed[y*n+x];
        const double phase = TwoPi*(2*x+y)/n-0.6;
        Check(std::abs(direct.imag())<1e-12 && std::abs(result.real()-direct.real())<1e-12,
            "Hermitian height differs from direct 2D inverse transform");
        Check(std::abs(result.real()-1.4*std::cos(phase))<1e-12 &&
            std::abs(result.imag()+1.4*2/std::sqrt(5.0)*std::sin(phase))<1e-12,
            "Direction, phase or horizontal sign is wrong");
    }
}

double Variance(const Band& band, unsigned n, double time)
{
    std::vector<Complex> h(n*n);
    for (unsigned y=0; y<n; ++y)
    for (unsigned x=0; x<n; ++x)
    {
        const auto& a=band.modes[y*n+x];
        const auto& b=band.modes[((n-y)%n)*n+(n-x)%n];
        const auto phase=std::polar(1.0,-a.omega*time);
        h[y*n+x] = Complex(a.real,a.imag)*phase + std::conj(Complex(b.real,b.imag)*phase);
    }
    Transform(h,n);
    double err=0,total=0;
    for (auto value : h)
    {
        total+=value.real()*value.real();
        err=std::max(err,std::abs(value.imag()));
    }
    Check(err<1e-7,"Nonzero imaginary wave residual");
    return total/(n*n);
}

void Energy(int preset,bool perf)
{
    const auto sea=Preset(preset,431);
    const auto s=Build(sea,perf);
    const double target=std::hypot(sea.wind.hs,sea.swell.hs);
    Check(std::abs(4*std::sqrt(s.variance)-target)<1e-6,"Target Hm0 mismatch");
    const auto n=s.side;
    double variance=0;
    for (unsigned b=0; b<s.count; ++b)
    {
        const auto& band=s.bands[b];
        Check(band.modes.size()==n*n && band.modes[0].omega==0,"Invalid frequency grid or DC");
        for (unsigned i=0; i<n; ++i)
            Check(band.modes[n*n/2+i].omega==0 && band.modes[i*n+n/2].omega==0,"Nyquist alias");
        for (double t : {1.0,11.5,52.37}) variance+=Variance(band,n,t)/3;
    }
    std::printf("preset=%d N=%u target=%.4f measured=%.4f slope RMS=%.4f %.4f %.4f\n",
        preset,n,target,4*std::sqrt(variance),std::sqrt(s.bands[0].slopeVariance),
        std::sqrt(s.bands[1].slopeVariance),std::sqrt(s.bands[2].slopeVariance));
    Check(std::abs(4*std::sqrt(variance)-target)<0.05*target,"Spatial variance drift");
    for (int i=0; i<=100; ++i)
    {
        const double k=0.3*TwoPi*n/Lengths[s.count-1]*i/100;
        double power=0;
        for (unsigned b=0; b<s.count; ++b) power+=PowerWindow(b,s.count,n,k);
        Check(std::abs(power-1)<1e-10,"Gap or duplicated energy between domains");
    }
}

// Parseval in the shared, unattenuated part of the 1536 m field. The first
// mobile handoff starts at 0.31*pi*128/1536, just above k=2*pi/80.
void CommonWaves(const Sea& sea, const Spectrum& full, const Spectrum& reduced)
{
    double reference=0, fast=0, difference=0, covariance=0;
    const auto index=[](int i,unsigned n) { return i<0 ? int(n)+i : i; };
    for (int y=-19;y<=19;++y)
    for (int x=-19;x<=19;++x)
    {
        if (std::hypot(double(x),double(y))*80>Lengths[0]) continue;
        const auto sample=[&](const Spectrum& s) {
            const auto& m=s.bands[0].modes[index(y,s.side)*s.side+index(x,s.side)];
            return Complex(m.real,m.imag);
        };
        const auto a=sample(full),b=sample(reduced);
        reference+=std::norm(a);
        fast+=std::norm(b);
        difference+=std::norm(a-b);
        covariance+=std::real(a*std::conj(b));
    }
    const double correlation=covariance/std::sqrt(reference*fast);
    const double relative=std::sqrt(difference/reference);
    std::printf("Hs %.2f low-pass 80m+: correlation %.8f relative RMS %.3f%%\n",
        std::hypot(sea.wind.hs,sea.swell.hs),correlation,100*relative);
    Check(correlation>0.999 && relative<0.04,"Common long-wave contour changed");
}

// Measure rather than assume that the normalized spectrum still peaks near
// the requested period. The two wind systems are isolated before sampling
// because their frequency lobes overlap in the storm preset.
void Peak(const Sea& source,bool wind)
{
    auto sea=source;
    (wind ? sea.swell : sea.wind).hs=0;
    const auto& wave=wind ? sea.wind : sea.swell;
    const auto field=Build(sea,false);
    std::array<double,128> bins{};
    double dirX=0,dirY=0;
    for (const auto& band : field.bands)
    for (unsigned i=0;i<band.modes.size();++i)
    {
        const auto& m=band.modes[i];
        if (!m.omega) continue;
        const double energy=std::norm(Complex(m.real,m.imag));
        const auto signedIndex=[&](unsigned k){return k<field.side/2 ? int(k) : int(k)-int(field.side);};
        dirX+=energy*m.inverseRadius*signedIndex(i%field.side);
        dirY+=energy*m.inverseRadius*signedIndex(i/field.side);
        // Linear frequency bins, width 1/64 of the requested peak frequency.
        const double f=64*m.omega*wave.period/TwoPi;
        if (f<bins.size()) bins[unsigned(f)]+=energy;
    }
    // A narrow 5-bin Gaussian limits the bias of a sparse swell grid.
    double bestPower=0,peak=0;
    for (int i=8;i<int(bins.size())-8;++i)
    {
        double power=0;
        for (int j=-7;j<=7;++j) power+=bins[i+j]*std::exp(-0.5*j*j/6.25);
        if (power>bestPower) { bestPower=power; peak=i+0.5; }
    }
    const double tp=64*wave.period/peak;
    const double direction=std::atan2(dirX,dirY)*360/TwoPi;
    std::printf("%s target %.2fs/%.0fdeg measured %.3fs %.2fm %.2fdeg\n",
        wind ? "wind" : "swell",wave.period,wave.direction,tp,Gravity*tp*tp/TwoPi,direction);
    Check(std::abs(tp/wave.period-1)<0.1,"Discrete spectrum peak drift");
    Check(std::abs(std::remainder(direction-wave.direction,360.0))<5,"Mean propagation direction drift");
}

void LongRun()
{
    const auto sea=Preset(2,431);
    auto source=Build(sea,false);
    const double time=86400.12345;
    const double epoch=std::floor(time/256)*256;
    const float local=float(time-epoch);
    auto rotated=source;
    AdvanceEpoch(rotated,epoch);
    double physical=0,localError=0,naive=0,total=0;
    for (unsigned b=0;b<source.count;++b)
    for (unsigned index=0;index<source.side*source.side;++index)
    {
        const auto& a=source.bands[b].modes[index];
        const auto& r=rotated.bands[b].modes[index];
        const Complex initial(a.real,a.imag);
        const double energy=std::norm(initial);
        if (energy<1e-26) continue;
        const auto signedIndex=[&](unsigned i){return i<source.side/2 ? double(i) : double(i)-source.side;};
        const double k=TwoPi*std::hypot(signedIndex(index%source.side),signedIndex(index/source.side))/Lengths[b];
        const double omega=std::sqrt(Gravity*k);
        const auto simulated=Complex(r.real,r.imag)*std::polar(1.0,-double(r.omega*local));
        const double phase=std::arg(simulated/initial);
        const double physicalDelta=std::remainder(phase+time*omega,TwoPi);
        const double localDelta=std::remainder(phase+time*a.omega,TwoPi);
        const double naiveDelta=std::remainder(double(a.omega*float(time))-time*a.omega,TwoPi);
        physical+=energy*physicalDelta*physicalDelta;
        localError+=energy*localDelta*localDelta;
        naive+=energy*naiveDelta*naiveDelta;
        total+=energy;
    }
    std::printf("24h crossing phase RMS rad: physical %.8g, epoch residual %.8g, unrebased %.8g\n",
        std::sqrt(physical/total),std::sqrt(localError/total),std::sqrt(naive/total));
    Check(std::sqrt(physical/total)<0.01 && std::sqrt(localError/total)<0.00002 && localError<naive,
        "Long-duration wave phase drift");
}

void Stability()
{
    auto sea=Preset(2,431);
    const auto full=Build(sea,false);
    auto reduced=Build(sea,true);
    const auto different=Build(Preset(2,123),true);
    const unsigned i=8*128+5;
    auto& a=reduced.bands[0].modes[i];
    const auto& b=full.bands[0].modes[8*256+5];
    const Complex original(a.real,a.imag);
    Check(std::abs(original)>1e-7 && std::abs(std::arg(original/Complex(b.real,b.imag)))<0.02,
        "Shared swell phase changed between quality settings");
    Check(a.real!=different.bands[0].modes[i].real,"Wave seed ignored");
    AdvanceEpoch(reduced,86400);
    const auto expected=original*std::polar(1.0,-86400.0*a.omega);
    Check(std::abs(Complex(a.real,a.imag)-expected)<1e-7,"Lost phase on epoch rollover");
    sea.wind={12,2,-350,8,10};
    sea.swell={12,20,360,90,1};
    const auto storm=Build(sea,true);
    Check(std::isfinite(storm.slopeVariance) && std::abs(storm.variance-18)<1e-5,"Extreme spectral inputs");
}
} // namespace

int main()
{
    Reference();
    for (int preset=0;preset<4;++preset)
        for (bool perf : {false,true}) Energy(preset,perf);
    for (int preset=0;preset<4;++preset)
    {
        const auto sea=Preset(preset,431);
        CommonWaves(sea,Build(sea,false),Build(sea,true));
        Peak(sea,true);
        Peak(sea,false);
    }
    LongRun();
    Stability();
    return failures ? 1 : 0;
}
