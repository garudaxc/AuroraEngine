cbuffer ViewParams_BloomUpsample : register(b0)
{
    float4 UpsampleParams;
#ifdef BLOOM_FINAL
    float Scatter;
#endif
};

Texture2D SourceMip : register(t0);
SamplerState SourceSampler : register(s0);

float3 SampleMip(float2 uv, float2 offset)
{
    return SourceMip.SampleLevel(SourceSampler, uv + offset, 0.0).rgb;
}

float3 Upsample(float2 position)
{
    float2 uv = position * UpsampleParams.xy;
    float2 d = UpsampleParams.zw;

    float3 tl = SampleMip(uv, float2(-d.x, -d.y));
    float3 tc = SampleMip(uv, float2( 0.0, -d.y));
    float3 tr = SampleMip(uv, float2( d.x, -d.y));
    float3 ml = SampleMip(uv, float2(-d.x,  0.0));
    float3 mc = SampleMip(uv, float2( 0.0,  0.0));
    float3 mr = SampleMip(uv, float2( d.x,  0.0));
    float3 bl = SampleMip(uv, float2(-d.x,  d.y));
    float3 bc = SampleMip(uv, float2( 0.0,  d.y));
    float3 br = SampleMip(uv, float2( d.x,  d.y));

    float3 result = (tl + tr + bl + br) * (1.0 / 16.0)
        + (tc + ml + mr + bc) * (2.0 / 16.0)
        + mc * (4.0 / 16.0);

    return max(result, 0.0);
}
