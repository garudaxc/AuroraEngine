cbuffer ViewParams : register(b0)
{
    row_major float4x4 worldToClip;
    float4 cameraRight;
    float4 cameraUp;
    row_major float4x4 localToWorld;
};

struct VertexOutput
{
    float4 position : SV_POSITION;
    float2 centerUV : TEXCOORD0;
    float4 color : COLOR0;
};

VertexOutput Main(float4 centerSize : POSITION0, float4 color : COLOR0, uint id : SV_VertexID)
{
    VertexOutput output;
    float2 corner = float2((id & 1) ? 1.0 : -1.0, (id & 2) ? 1.0 : -1.0);
    float3 center = mul(float4(centerSize.xyz, 1), localToWorld).xyz;
    float radius = centerSize.w * max(length(localToWorld[0].xyz), length(localToWorld[1].xyz));
    float3 world = center + radius * (corner.x * cameraRight.xyz + corner.y * cameraUp.xyz);
    output.position = mul(float4(world, 1), worldToClip);
    output.centerUV = corner;
    output.color = color;
    return output;
}
