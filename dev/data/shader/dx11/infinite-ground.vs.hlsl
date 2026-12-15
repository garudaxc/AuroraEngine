#include "view.hlsli"

cbuffer DrawParams : register(b1)
{
    float4x4 World;
    float4x4 NormalTransform;
};

struct GroundVertexOutput
{
    float4 position : SV_POSITION;
    float3 worldPosition : TEXCOORD0;
};

GroundVertexOutput Main(float4 position : POSITION)
{
    GroundVertexOutput output;
    float4 world = mul(position, World);
    output.position = mul(world, ViewProjection);
    output.worldPosition = world.xyz;
    return output;
}
