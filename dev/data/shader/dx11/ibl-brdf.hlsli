#ifndef GA_IBL_BRDF_HLSLI
#define GA_IBL_BRDF_HLSLI

Texture2D BrdfLut : register(t11);
SamplerState LutSampler : register(s2);

float3 SampleBrdfLut(float ndotv, float roughness)
{
    return BrdfLut.SampleLevel(LutSampler, float2(saturate(ndotv), saturate(roughness)), 0.0).rgb;
}

#endif
