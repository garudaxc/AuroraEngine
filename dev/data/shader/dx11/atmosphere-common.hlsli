#ifndef GA_ATMOSPHERE_COMMON
#define GA_ATMOSPHERE_COMMON

// All atmosphere distances are kilometres, with a local vertical along +Z.
// Split the quadratic into h*(2R+h) to avoid cancellation near sea level.
static const float AtmoR = 6360.0;
static const float AtmoPi = 3.14159265359;

float AtmoHorizon(float h)
{
    return -sqrt(max(h * (2.0 * AtmoR + h), 0.0)) / (AtmoR + h);
}

float AtmoBoundary(float h, float mu, out bool ground)
{
    float b = (AtmoR + h) * mu;
    ground = mu < AtmoHorizon(h);
    float c = ground ? h * (2.0 * AtmoR + h) : (h - 100.0) * (2.0 * AtmoR + h + 100.0);
    float root = sqrt(max(b * b - c, 0.0));
    if (ground) return c / max(root - b, 1e-6);
    return b < 0.0 ? root - b : -c / max(root + b, 1e-6);
}

float AtmoAltitude(float h, float mu, float d)
{
    float a = h * (2.0 * AtmoR + h) + d * (2.0 * (AtmoR + h) * mu + d);
    return max(0.0, a / (sqrt(max(0.0, AtmoR * AtmoR + a)) + AtmoR));
}

void AtmoMedium(float h, float aerosol, out float3 rayleigh, out float mie, out float3 extinction)
{
    rayleigh = float3(0.005802,0.013558,0.033100) * exp(-h * 0.125);
    float haze = aerosol * exp(-h / 1.2);
    mie = 0.003996 * haze;
    float ozone = saturate(1.0 - abs(h - 25.0) / 15.0);
    extinction = rayleigh + 0.004440 * haze + float3(0.000650,0.001881,0.000085) * ozone;
}

float3 AtmoSunT(Texture2D lut, SamplerState linearClamp, float hKm, float mu)
{
    float edge = AtmoHorizon(hKm);
    if (mu < edge) return 0;
    float2 q = sqrt(saturate(float2((mu - edge) / (1 - edge), hKm * 0.01)));
    return saturate(lut.SampleLevel(linearClamp, (q * float2(255,63) + 0.5) / float2(256,64), 0).rgb);
}

float3 AtmoMulti(Texture2D lut, SamplerState linearClamp, float hKm, float mu)
{
    float2 q = float2(mu * 0.5 + 0.5, sqrt(saturate(hKm * 0.01)));
    return lut.SampleLevel(linearClamp, (saturate(q) * 31.0 + 0.5) / 32.0, 0).rgb;
}

float2 AtmoAxis(float3 sun)
{
    float r2 = dot(sun.xy, sun.xy);
    return r2 > 1e-10 ? sun.xy * rsqrt(max(1e-10, r2)) : float2(1,0);
}

// Zenith and nadir have no azimuth. Concentrate rows around the horizon.
float2 AtmoSkyUV(float3 dir, float3 sunDir)
{
    float2 axis = AtmoAxis(sunDir);
    float2 xy = float2(dot(dir.xy, axis), dot(dir.xy, float2(-axis.y,axis.x)));
    if (dot(xy,xy) < 1e-10) xy = float2(1,0);
    float a = asin(clamp(dir.z, -1.0, 1.0)) * (2.0 / AtmoPi);
    return float2(atan2(xy.y,xy.x) / (2.0 * AtmoPi), sign(a) * sqrt(abs(a))) * float2(1,0.5) + 0.5;
}

float3 AtmoSkyRay(float2 uv, float3 sun)
{
    float2 axis = AtmoAxis(sun);
    float phi = (uv.x - 0.5) * (2.0 * AtmoPi);
    float v = 2.0 * uv.y - 1.0;
    float elev = v * abs(v) * (0.5 * AtmoPi);
    return float3((axis * cos(phi) + float2(-axis.y,axis.x) * sin(phi)) * cos(elev), sin(elev));
}

void AtmoIntegrate(Texture2D trans, Texture2D multi, SamplerState linearClamp,
    float hKm, float3 ray, float3 sun, float3 energy, float aerosol,
    float lengthKm, uint steps, out float3 S, out float3 T)
{
    float mu = clamp(dot(ray,sun), -1.0, 1.0);
    float phaseR = 3.0 * (1.0 + mu*mu) / (16.0 * AtmoPi);
    const float g = 0.8;
    float base = max(1.0 + g*g - 2.0*g*mu, 1e-5);
    float phaseM = (1.0 - g*g) / (4.0 * AtmoPi * base * sqrt(base));
    S = 0;
    T = 1;
    float begin = 0;
    [loop] for (uint i=0; i<steps; ++i)
    {
        float u = float(i+1)/float(steps);
        float end = lengthKm * u*u;
        float d = (begin + end) * 0.5;
        float h = AtmoAltitude(hKm,ray.z,d);
        float muSun = ((AtmoR+hKm)*sun.z + d*mu)/(AtmoR+h);
        float3 r, sigma;
        float m;
        AtmoMedium(h,aerosol,r,m,sigma);
        float3 src = AtmoSunT(trans,linearClamp,h,muSun) * (r*phaseR + m*phaseM)
            + AtmoMulti(multi,linearClamp,h,muSun) * (r+m);
        float ds = end - begin;
        float3 dt = exp(-ds*sigma);
        float3 weight = (1.0-dt) / max(sigma, 1e-9);
        S += T * src * lerp(ds.xxx, weight, step(1e-4, ds*sigma));
        T *= dt;
        begin = end;
    }
    S *= energy;
}
#endif
