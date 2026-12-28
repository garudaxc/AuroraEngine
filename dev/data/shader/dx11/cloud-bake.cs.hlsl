#include "atmosphere-common.hlsli"

cbuffer ComputeParams : register(b0)
{
    float4 SunAndAltitude;   // World direction and reference altitude (km)
    float4 EnergyAndAerosol;
    float4 Layer;            // Base and top in km, extinction per km, coverage
    uint4 Grid;              // Width, height, view steps, shadow steps
};
Texture2D Noise : register(t0);
Texture2D Transmittance : register(t1);
Texture2D MultiScattering : register(t2);
Texture2D ClearSky : register(t3);
SamplerState LinearClamp : register(s0);
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> CloudMap : register(u0);

float2 Slice(float2 xy, uint z)
{
    float2 tile = float2(z & 7u, (z >> 3) & 7u);
    return Noise.SampleLevel(LinearClamp, (tile * 66.0 + xy + 1.5) / 528.0, 0).rg;
}

float2 Field(float3 p)
{
    float3 f = frac(p);
    float3 q = frac(floor(p) / 64.0) * 64.0 + f * f * (3.0 - 2.0*f);
    uint z = uint(q.z);
    return lerp(Slice(q.xy, z), Slice(q.xy, z + 1), frac(q.z));
}

float Density(float3 p, float h, bool detail)
{
    float v = saturate((h - Layer.x) / (Layer.y - Layer.x));
    float profile = smoothstep(0, 0.14, v) * (1.0 - smoothstep(0.48, 1.0, v));
    float2 base = Field(p * float3(0.65, 0.65, 1.1));
    float shape = base.g * 0.45 + base.r * 0.32 + 0.23 * Field(p * 2.2).r;
    float d = shape + Layer.w * 0.81 - 0.83 - (1.0 - profile) * 0.35;
    if (detail && d > 0.0)
        d -= 0.09 * Field(p * 8.2).r + 0.045 * Field(p * 26.9).r;
    return saturate(d * 4.0) * profile;
}

// Stable positive intersection for rays from below the cloud shell.
float Shell(float h, float mu, float target)
{
    float b = (AtmoR+h)*mu;
    float c = (target-h)*(2*AtmoR+target+h);
    return c / (sqrt(b*b+c)+b);
}

float Phase(float mu, float g)
{
    float a = max(1.0 + g*g - 2.0*g*mu, 1e-4);
    return (1.0 - g*g) / (4.0*AtmoPi*a*sqrt(a));
}

[numthreads(8,8,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= Grid.xy)) return;
    float phi = ((id.x + 0.5) / Grid.x - 0.5) * (2.0 * AtmoPi);
    float elev = (id.y + 0.5) / Grid.y * (0.5 * AtmoPi);
    float3 ray = id.y + 1 == Grid.y ? float3(0,0,1) :
        float3(cos(phi)*cos(elev), sin(phi)*cos(elev), sin(elev));
    float h0 = SunAndAltitude.w;
    float3 sun = SunAndAltitude.xyz;
    float3 energy = EnergyAndAerosol.rgb;
    float start = Shell(h0, ray.z, Layer.x);
    float ds = (Shell(h0, ray.z, Layer.y) - start) / Grid.z;
    float mu = clamp(dot(ray, sun), -1, 1);
    float phase = lerp(Phase(mu, -0.23), Phase(mu, 0.77), 0.78);
    float3 sky = ClearSky.SampleLevel(LinearClamp, AtmoSkyUV(float3(0,0,1),sun),0).rgb;
    float3 L = 0;
    float T = 1;
    [loop] for (uint i=0; i<Grid.z && T > 0.003; ++i)
    {
        float d = start + (i+0.5)*ds;
        float3 p = d*ray;
        float h = AtmoAltitude(h0,ray.z,d);
        float rho = Density(p,h,true);
        if (rho <= 0.0) continue;
        float sunMu = ((AtmoR+h0)*sun.z + d*mu)/(AtmoR+h);
        float3 direct = AtmoSunT(Transmittance,LinearClamp,h,sunMu)*energy;
        float tau = 0, prev = 0;
        [loop] for (uint k=1; k<=Grid.w && tau < 8.0; ++k)
        {
            float s = float(k)/Grid.w;
            float end = s*s*(Layer.y-Layer.x)*2.0;
            float mid = 0.5*(prev+end);
            float hSun = AtmoAltitude(h,sunMu,mid);
            if (hSun < Layer.x || hSun > Layer.y) break;
            tau += Density(p + mid*sun,hSun,false) * Layer.z * (end-prev);
            prev = end;
        }
        float height = saturate((h-Layer.x)/(Layer.y-Layer.x));
        float3 ambient = sky * (0.32 + 0.58*height);
        float3 J = ambient + direct * (phase*exp(-tau) + 0.035*exp(-0.35*tau));
        float t = exp(-Layer.z*rho*ds);
        L += T*(1-t)*J;
        T *= t;
    }
    float3 S, airT;
    AtmoIntegrate(Transmittance,MultiScattering,LinearClamp,h0,ray,sun,energy,
        EnergyAndAerosol.w,start,8,S,airT);
    float fade = smoothstep(0.0,0.055,ray.z);
    CloudMap[id.xy] = float4(min(65000.0, (airT*L + (1-T)*S)*fade), lerp(1.0,T,fade));
}
