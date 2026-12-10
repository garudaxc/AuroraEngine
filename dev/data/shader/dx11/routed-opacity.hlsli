cbuffer MaterialParams : register(b2)
{
    float AlphaCutoff;
};

Texture2D OpacityMap : register(t5);
SamplerState BaseSampler : register(s0);

float2 TextureUv(float2 uv)
{
    return float2(uv.x, 1.0 - uv.y);
}

void ClipRoutedOpacity(float2 uv)
{
    clip(OpacityMap.Sample(BaseSampler, TextureUv(uv)).r - AlphaCutoff);
}
