#include "Render/Ocean/OceanSpectrum.h"

#include <algorithm>
#include <cmath>

namespace Aurora::OceanSpectrum
{
namespace
{
constexpr double Degrees = TwoPi/360.0;

std::uint32_t Mix(std::uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

double Uniform(std::uint32_t value)
{
    return (double(Mix(value))+0.5)/4294967296.0;
}

struct Distribution
{
    double peak, x, y, concentration, logGamma;

    explicit Distribution(const Train& wave)
        : peak(TwoPi/wave.period), x(std::sin(wave.direction*Degrees)),
          y(std::cos(wave.direction*Degrees)),
          concentration(std::log(2.0)/(1-std::cos(wave.spread*Degrees))),
          logGamma(std::log(wave.gamma)) {}

    double Weight(double omega, double dirX, double dirY) const
    {
        // JONSWAP shape per radian/s times a directional von Mises lobe.
        // Constant prefactors are absorbed by each train's Hm0 normalization.
        const double q = peak/omega;
        const double r = (omega/peak-1)/(omega<=peak ? 0.07 : 0.09);
        const double angular = concentration*(dirX*x + dirY*y - 1);
        return q*q*q*q*q*std::exp(-1.25*q*q*q*q + logGamma*std::exp(-0.5*r*r) + angular);
    }
};

struct Coefficient
{
    double re = 0, im = 0;
    double Power() const { return re*re + im*im; }
};

Coefficient Draw(double weight, std::uint32_t key)
{
    // Unit-power circular Gaussian. The signed mode indices, not the
    // memory offset, determine its phase at both grid resolutions.
    const double radius = std::sqrt(-weight*std::log(Uniform(key)));
    const double phase = TwoPi*Uniform(key ^ 0xad90777du);
    return {radius*std::cos(phase), radius*std::sin(phase)};
}

double Pass(double k, double nyquist, bool last)
{
    // Hand off before the grid's central-difference derivative flattens.
    const double lo = last ? 0.64 : 0.31, hi = last ? 0.94 : 0.60;
    const double t = std::clamp((k/nyquist-lo)/(hi-lo),0.0,1.0);
    return 1.0-t*t*(3.0-2.0*t);
}

int Signed(unsigned index, unsigned n)
{
    return index<n/2 ? int(index) : int(index)-int(n);
}
} // namespace

bool Train::operator==(const Train& b) const
{
    return hs==b.hs && period==b.period && direction==b.direction &&
        spread==b.spread && gamma==b.gamma;
}

bool Sea::operator==(const Sea& b) const
{
    return seed==b.seed && wind==b.wind && swell==b.swell;
}

Sea Preset(int preset, std::uint32_t seed)
{
    switch (preset)
    {
    case 0: return {{0.15,2.4,0,32,2.4},{0.25,8,20,16,4.0},seed};
    case 1: return {{0.25,3,0,32,2.8},{1.80,11,30,13,5.0},seed};
    case 3: return {{4.20,8.5,0,29,3.3},{1.60,11,25,16,4.5},seed};
    default: return {{1.20,5,0,27,3.3},{1.80,10,65,14,5.0},seed};
    }
}

double PowerWindow(unsigned index, unsigned count, unsigned side, double k)
{
    const double scale = 0.5*TwoPi*side;
    const double outer = Pass(k,scale/Lengths[index],index+1==count);
    return index ? outer - Pass(k,scale/Lengths[index-1],false) : outer;
}

Spectrum Build(const Sea& sea, bool performance)
{
    Spectrum result;
    const unsigned n = result.side = performance ? 128 : 256;
    const unsigned count = result.count = performance ? 2 : 3;
    const Distribution wind(sea.wind), swell(sea.swell);
    struct Sample { Coefficient wind, swell; };
    std::vector<Sample> samples(n*n*count);
    double windPower = 0, swellPower = 0;
    for (unsigned b=0; b<count; ++b)
    {
        auto& modes = result.bands[b].modes;
        modes.resize(n*n);
        const double dk = TwoPi/Lengths[b];
        const auto salt = Mix(sea.seed ^ ((b+1)*0x9e3779b9u));
        for (unsigned y=0; y<n; ++y)
        for (unsigned x=0; x<n; ++x)
        {
            // Zero the DC and Nyquist edges. No self-conjugate imaginary
            // coefficient can survive a time rotation on these axes.
            if ((x==0 && y==0) || x==n/2 || y==n/2) continue;
            const int i = Signed(x,n), j = Signed(y,n);
            const double r = std::sqrt(double(i*i+j*j));
            const double k = dk*r;
            const double window = PowerWindow(b,count,n,k);
            if (window<=0) continue;
            const double omega = std::sqrt(Gravity*k);
            auto& m = modes[y*n+x];
            m.omega = float(omega);
            m.inverseRadius = float(1/r);

            // d(omega) d(theta) = omega / (2 k^2) dk_x dk_y.
            const double scale = window*omega*dk*dk/(2*k*k);
            const auto key = Mix(salt ^ (std::uint32_t(i)&65535u) ^ (std::uint32_t(j)<<16));
            auto& s = samples[(b*n+y)*n+x];
            s.wind = Draw(scale*wind.Weight(omega,i/r,j/r), key);
            s.swell = Draw(scale*swell.Weight(omega,i/r,j/r), key ^ 0x623abf13u);
            windPower += s.wind.Power();
            swellPower += s.swell.Power();
        }
    }

    // h(k,t)=a(k)e^-iwt + conj(a(-k))e^iwt. The inverse transform is a
    // direct sum, so the time-averaged variance is 2 sum |a|^2.
    const double windScale = windPower>0 ? sea.wind.hs/(4*std::sqrt(2*windPower)) : 0;
    const double swellScale = swellPower>0 ? sea.swell.hs/(4*std::sqrt(2*swellPower)) : 0;
    double total = 0;
    for (unsigned b=0; b<count; ++b)
    for (unsigned index=0; index<n*n; ++index)
    {
        const auto& s = samples[b*n*n+index];
        auto& m = result.bands[b].modes[index];
        m.real = float(s.wind.re*windScale + s.swell.re*swellScale);
        m.imag = float(s.wind.im*windScale + s.swell.im*swellScale);
        total += 2*(double(m.real)*m.real + double(m.imag)*m.imag);
    }
    // Two independent finite realizations have a small residual cross term.
    const double target = (sea.wind.hs*sea.wind.hs+sea.swell.hs*sea.swell.hs)/16;
    const double correction = total>0 ? std::sqrt(target/total) : 0;
    for (unsigned b=0; b<count; ++b)
    {
        auto& band = result.bands[b];
        for (auto& m : band.modes)
        {
            m.real = float(m.real*correction);
            m.imag = float(m.imag*correction);
            const double k = double(m.omega)*m.omega/Gravity;
            const double p = 2*(double(m.real)*m.real + double(m.imag)*m.imag);
            band.variance += p;
            band.slopeVariance += p*k*k;
            band.meanK += p*k;
        }
        if (band.variance>0) band.meanK /= band.variance;
        result.variance += band.variance;
        result.slopeVariance += band.slopeVariance;
    }
    return result;
}

void AdvanceEpoch(Spectrum& spectrum, double elapsed)
{
    if (elapsed==0) return;
    for (auto& band : spectrum.bands)
    for (auto& m : band.modes)
    {
        if (!m.inverseRadius) continue;
        const double phase = double(m.omega)*elapsed;
        const double c = std::cos(phase), s = std::sin(phase);
        const float re = float(m.real*c + m.imag*s);
        m.imag = float(m.imag*c - m.real*s);
        m.real = re;
    }
}
} // namespace Aurora::OceanSpectrum
