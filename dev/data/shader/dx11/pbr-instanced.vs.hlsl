#include "view.hlsli"
#include "pbr-vertex.hlsli"

cbuffer DrawParams : register(b1)
{
    float4x4 World;
};

struct PbrInstancedVertexOutput
{
    float4 position : SV_POSITION;
    float3 worldPosition : TEXCOORD0;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float2 uv0 : TEXCOORD1;
    float4 surfaceMasks : COLOR1;
    float4 instanceColor : COLOR0;
};

PbrInstancedVertexOutput Main(
    float4 position : POSITION0,
    float3 normal : NORMAL0,
    float4 tangent : TANGENT0,
    #if defined(PROCEDURAL_MASKS)
    float4 masks : BLENDWEIGHT0,
#endif
    float2 uv0 : TEXCOORD0,
    float4 instRow0 : TEXCOORD1,
    float4 instRow1 : TEXCOORD2,
    float4 instRow2 : TEXCOORD3,
    float4 instColor : COLOR0)
{
    PbrInstancedVertexOutput output;
    const float4 localPos = float4(
        dot(position, instRow0),
        dot(position, instRow1),
        dot(position, instRow2),
        1.0);
    const float4 world = mul(localPos, World);
    output.position = mul(world, ViewProjection);
    output.worldPosition = world.xyz;

    const float3x3 instLinear = float3x3(
        instRow0.x, instRow1.x, instRow2.x,
        instRow0.y, instRow1.y, instRow2.y,
        instRow0.z, instRow1.z, instRow2.z);
    const float3x3 fullLinear = mul(instLinear, (float3x3)World);
    const float3x3 cofactor = float3x3(
        cross(fullLinear[1], fullLinear[2]),
        cross(fullLinear[2], fullLinear[0]),
        cross(fullLinear[0], fullLinear[1]));
    const float detSign = determinant(fullLinear) < 0.0 ? -1.0 : 1.0;

    output.normal = mul(normal, cofactor) * detSign;
    output.tangent = float4(mul(tangent.xyz, fullLinear), tangent.w * detSign);
    output.uv0 = uv0;
#if defined(PROCEDURAL_MASKS)
    output.surfaceMasks = masks;
#else
    output.surfaceMasks = 0;
#endif
    output.instanceColor = instColor;
    return output;
}
