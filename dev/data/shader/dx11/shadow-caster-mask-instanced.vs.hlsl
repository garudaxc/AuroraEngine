#include "shadow-caster-mask.hlsli"

cbuffer ViewParams : register(b0)
{
    float4x4 ShadowWorldToClip;
};

cbuffer DrawParams : register(b1)
{
    float4x4 World;
};

MaskCasterOutput Main(
    float4 position : POSITION0,
    float2 uv0 : TEXCOORD0,
    float4 instRow0 : TEXCOORD1,
    float4 instRow1 : TEXCOORD2,
    float4 instRow2 : TEXCOORD3)
{
    MaskCasterOutput output;
    const float4 localPos = float4(dot(position, instRow0), dot(position, instRow1),
        dot(position, instRow2), 1.0);
    output.position = mul(mul(localPos, World), ShadowWorldToClip);
    output.opacityUv = uv0;
    return output;
}
