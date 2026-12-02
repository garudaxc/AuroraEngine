cbuffer ViewParams : register(b0)
{
    float4x4 ShadowWorldToClip;
};

cbuffer DrawParams : register(b1)
{
    float4x4 World;
};

float4 Main(float4 position : POSITION) : SV_POSITION
{
    return mul(mul(position, World), ShadowWorldToClip);
}
