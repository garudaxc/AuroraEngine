// Minimal clip-space transform for the infinite ground quad in the shared RT G-Buffer pass.
#include "view.hlsli"

cbuffer DrawParams : register(b1)
{
    float4x4 World;
};

float4 Main(float3 position : POSITION) : SV_POSITION
{
    float4 world = mul(float4(position, 1.0), World);
    return mul(world, ViewProjection);
}
