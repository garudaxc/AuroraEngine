#ifndef GA_ENVIRONMENT_HLSLI
#define GA_ENVIRONMENT_HLSLI

TextureCube EnvironmentRadiance : register(t6);
SamplerState EnvironmentSampler : register(s1);

cbuffer ViewParams_Environment : register(b4)
{
    float3 EnvironmentSH0;
    float3 EnvironmentSH1;
    float3 EnvironmentSH2;
    float3 EnvironmentSH3;
    float3 EnvironmentSH4;
    float3 EnvironmentSH5;
    float3 EnvironmentSH6;
    float3 EnvironmentSH7;
    float3 EnvironmentSH8;
};

#if defined(GA_PHYSICAL_SKY)
#include "physical-environment.hlsli"
#endif

#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
// Keep the nine-coefficient asset and binding layout, evaluate only bands 0 and 1.
float3 EvaluateDiffuseSH(float3 n, float3 c0, float3 c1, float3 c2, float3 c3)
{
    return max(0.282094791774 * c0 + 0.488602511903 * (c1 * n.y + c2 * n.z + c3 * n.x), 0.0);
}
#else
float3 EvaluateDiffuseSH(float3 n, float3 c0, float3 c1, float3 c2, float3 c3, float3 c4,
    float3 c5, float3 c6, float3 c7, float3 c8)
{
    // Both projections include Lambert convolution and division by pi.
    float x = n.x;
    float y = n.y;
    float z = n.z;
    float3 diffuse = 0.282094791774 * c0 +
        0.488602511903 * (c1 * y + c2 * z + c3 * x) +
        1.092548430592 * (c4 * (x*y) + c5 * (y*z) + c7 * (x*z)) +
        0.315391565253 * c6 * (3.0*z*z - 1.0) +
        0.546274215296 * c8 * (x*x - y*y);
    return max(diffuse, 0.0);
}
#endif

float3 SampleDiffuseEnvironment(float3 normal)
{
    float3 color;
#if defined(GA_PHYSICAL_SKY)
    // Branch once to keep atlas reads off the static b4 path under FXC.
    [branch] if (AtmosphereGrid.x > 0)
    {
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
        color = EvaluateDiffuseSH(normal,
            SkyLightingAtlas.Load(int3(0,0,0)).rgb, SkyLightingAtlas.Load(int3(1,0,0)).rgb,
            SkyLightingAtlas.Load(int3(2,0,0)).rgb, SkyLightingAtlas.Load(int3(3,0,0)).rgb);
#else
        color = EvaluateDiffuseSH(normal,
            SkyLightingAtlas.Load(int3(0,0,0)).rgb, SkyLightingAtlas.Load(int3(1,0,0)).rgb,
            SkyLightingAtlas.Load(int3(2,0,0)).rgb, SkyLightingAtlas.Load(int3(3,0,0)).rgb,
            SkyLightingAtlas.Load(int3(4,0,0)).rgb, SkyLightingAtlas.Load(int3(5,0,0)).rgb,
            SkyLightingAtlas.Load(int3(6,0,0)).rgb, SkyLightingAtlas.Load(int3(7,0,0)).rgb,
            SkyLightingAtlas.Load(int3(8,0,0)).rgb);
#endif
    }
    else
#endif
    {
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
        color = EvaluateDiffuseSH(normal, EnvironmentSH0, EnvironmentSH1, EnvironmentSH2, EnvironmentSH3);
#else
        color = EvaluateDiffuseSH(normal, EnvironmentSH0, EnvironmentSH1, EnvironmentSH2,
            EnvironmentSH3, EnvironmentSH4, EnvironmentSH5, EnvironmentSH6, EnvironmentSH7, EnvironmentSH8);
#endif
    }
    return color;
}

float3 SampleSpecularEnvironment(float3 reflection, float roughness)
{
    float3 color;
#if defined(GA_PHYSICAL_SKY)
    [branch] if (AtmosphereGrid.x > 0)
        color = AtmoSpecular(reflection,roughness);
    else
#endif
    {
        uint width, height, levels;
        EnvironmentRadiance.GetDimensions(0, width, height, levels);
        color = EnvironmentRadiance.SampleLevel(EnvironmentSampler, reflection, roughness * (levels - 1)).rgb;
    }
    return color;
}

#endif
