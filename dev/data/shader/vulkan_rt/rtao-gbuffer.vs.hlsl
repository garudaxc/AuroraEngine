#include "view.hlsli"
#include "pbr-vertex.hlsli"

cbuffer DrawParams : register(b1)
{
    float4x4 World;
    float4x4 NormalTransform;
};

PbrVertexOutput Main(float4 position : POSITION, float3 normal : NORMAL, float4 tangent : TANGENT,
    float2 uv0 : TEXCOORD0)
{
    PbrVertexOutput output;
    float4 world = mul(position, World);
    output.position = mul(world, ViewProjection);
    output.worldPosition = world.xyz;
    output.normal = mul(normal, (float3x3)NormalTransform);
    output.tangent = float4(mul(tangent.xyz, (float3x3)World),
        tangent.w * (determinant((float3x3)World) < 0.0 ? -1.0 : 1.0));
    output.uv0 = uv0;
    return output;
}
