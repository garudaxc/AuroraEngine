#include "view.hlsli"
#include "pbr-vertex.hlsli"

cbuffer DrawParams : register(b1)
{
    float4x4 World;
    float4x4 NormalTransform;
#if !defined(PROCEDURAL_MASKS)
    float MarkingLodScale;
#endif
};

PbrVertexOutput Main(float4 position : POSITION, float3 normal : NORMAL, float4 tangent : TANGENT,
#if defined(PROCEDURAL_MASKS)
    float4 masks : BLENDWEIGHT0,
#endif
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
#if defined(PROCEDURAL_MASKS)
    output.surfaceMasks = masks;
#else
    output.surfaceMasks = 0;
    if (MarkingLodScale != 0)
    {
        // Ink batches can span several LODs. All four corners have the
        // same owner sphere, so a distant glyph is rejected as one unit.
        if (MarkingLodScale > 0 && tangent.w > 0)
        {
            float3 center = mul(float4(tangent.xyz, 1), World).xyz;
            float3 delta = center - CameraPosition;
            float limit = tangent.w * MarkingLodScale;
            if (dot(delta, delta) >= limit * limit)
                output.position = float4(0, 0, -1, 1);
        }
        output.tangent = 0;
    }
#endif
    return output;
}
