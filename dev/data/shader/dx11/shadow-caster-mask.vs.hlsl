#include "shadow-caster-mask.hlsli"

cbuffer ViewParams : register(b0)
{
    float4x4 ShadowWorldToClip;
};

cbuffer DrawParams : register(b1)
{
    float4x4 World;
};

MaskCasterOutput Main(float4 position : POSITION, float2 uv0 : TEXCOORD0)
{
    MaskCasterOutput output;
    output.position = mul(mul(position, World), ShadowWorldToClip);
    output.opacityUv = uv0;
    return output;
}
