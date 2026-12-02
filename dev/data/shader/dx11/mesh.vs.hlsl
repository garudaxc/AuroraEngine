#include "view.hlsli"
#include "mesh-output.hlsli"

cbuffer DrawParams : register(b1)
{
    float4x4 World;
    float4x4 NormalTransform;
};

MeshVertexOutput Main(float4 position : POSITION, float3 normal : NORMAL,
                  float2 materialUv : TEXCOORD0, float2 checkerUv : TEXCOORD1, float4 color : COLOR0)
{
    MeshVertexOutput output;
    float4 world = mul(position, World);
    output.position = mul(world, ViewProjection);
    output.worldPosition = world.xyz;
    output.normal = mul(normal, (float3x3)NormalTransform);
    output.materialUv = materialUv;
    output.checkerUv = checkerUv;
    output.color = color;
    return output;
}
