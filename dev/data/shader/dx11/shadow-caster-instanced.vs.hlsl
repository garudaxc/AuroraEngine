cbuffer ViewParams : register(b0)
{
    float4x4 ShadowWorldToClip;
};

cbuffer DrawParams : register(b1)
{
    float4x4 World;
};

float4 Main(
    float4 position : POSITION0,
    float4 instRow0 : TEXCOORD1,
    float4 instRow1 : TEXCOORD2,
    float4 instRow2 : TEXCOORD3) : SV_POSITION
{
    const float4 localPos = float4(
        dot(position, instRow0),
        dot(position, instRow1),
        dot(position, instRow2),
        1.0);
    return mul(mul(localPos, World), ShadowWorldToClip);
}
