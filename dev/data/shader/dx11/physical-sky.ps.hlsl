#include "atmosphere-common.hlsli"

cbuffer ViewParams_Sky : register(b0)
{
    float4x4 ClipToSky;
    float4 PhysicalSun;      // direction, camera altitude
    float4 PhysicalEnergy;   // solar irradiance, clouds enabled
};

Texture2D SkyView : register(t0);
Texture2D CloudMap : register(t1);
Texture2D Transmission : register(t2);
SamplerState SkySampler : register(s0);
SamplerState LinearClamp : register(s1);

float4 Main(float4 position : SV_POSITION, float2 ndc : TEXCOORD0) : SV_TARGET
{
    float3 ray = normalize(mul(float4(ndc,0,1),ClipToSky).xyz);
    float3 sun = PhysicalSun.xyz;
    float3 L = SkyView.SampleLevel(SkySampler,AtmoSkyUV(ray,sun),0).rgb;
    const float radius = 0.00465;
    float d = length(ray-sun);
    float aa = clamp(fwidth(d)*0.5, 1e-6, radius);
    float cover = 1-smoothstep(radius-aa,radius+aa,d);
    if (cover>0)
    {
        float3 T = AtmoSunT(Transmission,LinearClamp,PhysicalSun.w,ray.z);
        L += cover * PhysicalEnergy.rgb * T / (AtmoPi * sin(radius)*sin(radius));
    }
    if (PhysicalEnergy.w > 0 && ray.z>0)
    {
        float2 xy = dot(ray.xy,ray.xy) < 1e-10 ? float2(1,0) : ray.xy;
        float u = atan2(xy.y,xy.x)/(2.0*AtmoPi)+0.5;
        float v = asin(saturate(ray.z))/(0.5*AtmoPi);
        float4 cloud = CloudMap.SampleLevel(SkySampler,float2(u,v),0);
        L = cloud.rgb + saturate(cloud.a)*L;
    }
    return float4(clamp(L,0.0,65000.0),1);
}
