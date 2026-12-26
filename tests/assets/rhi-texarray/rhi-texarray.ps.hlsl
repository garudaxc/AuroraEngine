Texture2DArray LayerArray : register(t1);
SamplerState LinearWrap : register(s1);

cbuffer MaterialParams : register(b2)
{
    float SliceIndex;
    float3 Pad0;
};

struct PsIn
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float height : TEXCOORD1;
};

float4 Main(PsIn input) : SV_TARGET
{
    float3 layerColor = LayerArray.Sample(LinearWrap, float3(0.5, 0.5, SliceIndex)).rgb;
    return float4(layerColor.r, layerColor.g, saturate(input.height), 1.0);
}
