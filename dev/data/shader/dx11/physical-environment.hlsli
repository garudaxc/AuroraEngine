#ifndef GA_PHYSICAL_ENVIRONMENT
#define GA_PHYSICAL_ENVIRONMENT

cbuffer ViewParams_Atmosphere : register(b11)
{
    float4 AtmosphereGrid;   // face edge (0 = static environment), max mip, slices, 1/far corner
    float4 AtmosphereRight;  // world axes, projection scales
    float4 AtmosphereUp;
    float4 AtmosphereForward;
};
Texture2D SkyLightingAtlas : register(t14);
Texture2D AerialAtlas : register(t15);

float3 AtmosphereSunTransmittance()
{
    float3 t = 1;
    [branch] if (AtmosphereGrid.x > 0) t = SkyLightingAtlas.Load(int3(9,0,0)).rgb;
    return t;
}

float3 AtmoFace(float3 d)
{
    float3 a = abs(d);
    if (a.x >= max(a.y,a.z))
        return float3(float2(d.x>=0 ? -d.z : d.z,-d.y)/max(a.x,1e-6),d.x>=0 ? 0 : 1);
    if (a.y >= a.z)
        return float3(float2(d.x,d.y>=0 ? d.z : -d.z)/max(a.y,1e-6),d.y>=0 ? 2 : 3);
    return float3(float2(d.z>=0 ? d.x : -d.x,-d.y)/max(a.z,1e-6),d.z>=0 ? 4 : 5);
}

float3 AtmoLevel(float3 face, float level)
{
    float edge = AtmosphereGrid.x;
    float width = edge * exp2(-level);
    float2 p = float2(face.z*(width+2), 1+2*(edge-width)+2*level) + 1 + (face.xy*0.5+0.5)*width;
    float2 size = float2(6*(edge+2),2*(edge+AtmosphereGrid.y+1));
    return SkyLightingAtlas.SampleLevel(EnvironmentSampler,p/size,0).rgb;
}

float3 AtmoSpecular(float3 reflection, float roughness)
{
    float3 face = AtmoFace(reflection);
    float lod = saturate(roughness)*AtmosphereGrid.y;
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
    return AtmoLevel(face, round(lod));
#else
    float mip = floor(lod);
    return lerp(AtmoLevel(face,mip),AtmoLevel(face,min(AtmosphereGrid.y,mip+1)),frac(lod));
#endif
}

#include "aerial-sampling.hlsli"

float3 AtmoAerial(float3 color, float3 dir)
{
    float z = dot(dir,AtmosphereForward.xyz);
    float2 uv = float2(dot(dir,AtmosphereRight.xyz),-dot(dir,AtmosphereUp.xyz));
    uv = saturate(uv * float2(AtmosphereRight.w,AtmosphereUp.w) * (0.5/max(z,1e-4)) + 0.5);
    float n = AtmosphereGrid.z;
    float slice = sqrt(saturate(length(dir)*AtmosphereGrid.w))*(n-1);
    float2 a = AtmoAerialUV(uv,floor(slice),n);
    float2 b = AtmoAerialUV(uv,min(n-1,floor(slice)+1),n);
    float3 S = lerp(AerialAtlas.SampleLevel(EnvironmentSampler,a,0).rgb,
                    AerialAtlas.SampleLevel(EnvironmentSampler,b,0).rgb,frac(slice));
    float3 T = lerp(AerialAtlas.SampleLevel(EnvironmentSampler,a+float2(0,0.5),0).rgb,
                    AerialAtlas.SampleLevel(EnvironmentSampler,b+float2(0,0.5),0).rgb,frac(slice));
    return color*T+S;
}
#endif
