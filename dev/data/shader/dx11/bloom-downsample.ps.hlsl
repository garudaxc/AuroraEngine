cbuffer ViewParams_BloomDownsample : register(b0)
{
    float4 TargetAndSourceInvSize;
};

Texture2D SourceMip : register(t0);
SamplerState SourceSampler : register(s0);

float3 SampleMip(float2 uv, float2 offset)
{
    return SourceMip.SampleLevel(SourceSampler, uv + offset * TargetAndSourceInvSize.zw, 0.0).rgb;
}

float4 Main(float4 position : SV_POSITION) : SV_TARGET
{
    float2 uv = position.xy * TargetAndSourceInvSize.xy;

    float3 a = SampleMip(uv, float2(-2.0, -2.0));
    float3 b = SampleMip(uv, float2( 0.0, -2.0));
    float3 c = SampleMip(uv, float2( 2.0, -2.0));
    float3 d = SampleMip(uv, float2(-2.0,  0.0));
    float3 e = SampleMip(uv, float2( 0.0,  0.0));
    float3 f = SampleMip(uv, float2( 2.0,  0.0));
    float3 g = SampleMip(uv, float2(-2.0,  2.0));
    float3 h = SampleMip(uv, float2( 0.0,  2.0));
    float3 i = SampleMip(uv, float2( 2.0,  2.0));

    float3 j = SampleMip(uv, float2(-1.0, -1.0));
    float3 k = SampleMip(uv, float2( 1.0, -1.0));
    float3 l = SampleMip(uv, float2(-1.0,  1.0));
    float3 m = SampleMip(uv, float2( 1.0,  1.0));

    float3 result = e * 0.125
        + (a + c + g + i) * 0.03125
        + (b + d + f + h) * 0.0625
        + (j + k + l + m) * 0.125;

    return float4(max(result, 0.0), 1.0);
}
