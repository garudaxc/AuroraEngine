Texture2D<float4> HairLayer : register(t0);

float4 Main(float4 position : SV_POSITION, float2 ndc : TEXCOORD0) : SV_TARGET
{
    return HairLayer.Load(int3(position.xy, 0));
}
