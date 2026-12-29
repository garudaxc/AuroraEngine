cbuffer ViewParams : register(b0)
{
    row_major float4x4 worldToClip;
};

struct SpriteVertex
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    float dissolve : TEXCOORD1;
    nointerpolation float2 age : TEXCOORD2;
};

SpriteVertex Main(float4 center : POSITION0, float4 halfX : TEXCOORD0,
    float4 halfY : TEXCOORD1, float4 color : COLOR0, uint id : SV_VertexID)
{
    SpriteVertex result;
    float2 corner = float2((id & 1) ? 1 : -1, (id & 2) ? 1 : -1);
    float3 world = center.xyz + corner.x * halfX.xyz + corner.y * halfY.xyz;
    result.position = mul(float4(world, 1), worldToClip);
    result.uv = corner * float2(0.5,-0.5) + 0.5;
    // Interpolating a constant 0.25 can produce 0.24999998 and select the previous atlas cell.
    result.age = float2(halfX.w, halfY.w);
    result.color = color;
    result.dissolve = center.w;
    return result;
}
