Texture2D<float> HeightTex : register(t0);
SamplerState LinearClamp : register(s0);

struct VsIn
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float4 color : COLOR0;
};

struct VsOut
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float height : TEXCOORD1;
};

VsOut Main(VsIn input)
{
    VsOut o;
    o.position = float4(input.position.xy, 0.5, 1.0);
    o.uv = input.uv0;
    o.height = HeightTex.SampleLevel(LinearClamp, float2(0.5, 0.5), 0.0).r;
    return o;
}
