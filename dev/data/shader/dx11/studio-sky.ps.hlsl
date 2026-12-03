#include "environment.hlsli"

cbuffer ViewParams_Sky : register(b0)
{
    float4x4 ClipToSky;
};

float4 Main(float4 position : SV_POSITION, float2 ndc : TEXCOORD0) : SV_TARGET
{
    float3 ray = mul(float4(ndc, 0.0, 1.0), ClipToSky).xyz;
    return float4(EnvironmentRadiance.SampleLevel(EnvironmentSampler, ray, 0).rgb, 1.0);
}
