cbuffer MaterialParams : register(b2)
{
    float4 BaseColor;
    float DisplayPattern;
};

Texture2D BaseTexture : register(t0);
SamplerState BaseSampler : register(s0);

float3 SurfaceColor(float2 materialUv, float2 checkerUv)
{
    if (DisplayPattern == 1.0)
        return BaseColor.rgb * BaseTexture.Sample(BaseSampler, float2(materialUv.x, 1.0 - materialUv.y)).rgb;
    if (DisplayPattern == 2.0)
    {
        float2 cell = checkerUv * 8.0;
        float parity = frac(0.5 * (floor(cell.x) + floor(cell.y))) * 2.0;
        float blend = saturate(max(fwidth(cell.x), fwidth(cell.y)));
        return lerp(0.055, 0.8, lerp(parity, 0.5, blend));
    }
    return BaseColor.rgb;
}

#include "display.hlsli"
