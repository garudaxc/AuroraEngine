Texture2D Density : register(t0);
SamplerState DensitySampler : register(s0);
cbuffer MaterialParams : register(b0)
{
    float4 appearance; // strength, use density texture
};

float4 Main(float4 position : SV_POSITION, float2 centerUV : TEXCOORD0, float4 color : COLOR0) : SV_TARGET
{
    float edge = saturate(1 - dot(centerUV, centerUV));
    float shape = edge * edge;
    if (appearance.y > 0.5)
        shape *= 0.25 + 0.75 * Density.Sample(DensitySampler, centerUV * 0.5 + 0.5).r;
    float coverage = shape * color.a * appearance.x;
    return float4(color.rgb * coverage, coverage);
}
