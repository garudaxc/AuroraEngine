#ifdef BLOOM_COMPUTE
cbuffer ComputeParams : register(b0)
#else
cbuffer ViewParams_BloomPrefilter : register(b0)
#endif
{
    float4 ViewportPixels;
    float4 TargetAndSourceInvSize;
    float4 ThresholdParams;
    float4 ExposureClamp;
};

Texture2D SceneColor : register(t0);
SamplerState SceneSampler : register(s0);

float3 SampleTap(float2 srcPixel, float2 pixelOffset)
{
    float2 p = clamp(srcPixel + pixelOffset, ViewportPixels.xy + 0.5, ViewportPixels.zw - 0.5);
    float3 c = SceneColor.SampleLevel(SceneSampler, p * TargetAndSourceInvSize.zw, 0.0).rgb;
    c.r = isfinite(c.r) ? clamp(c.r, 0.0, ExposureClamp.y) : 0.0;
    c.g = isfinite(c.g) ? clamp(c.g, 0.0, ExposureClamp.y) : 0.0;
    c.b = isfinite(c.b) ? clamp(c.b, 0.0, ExposureClamp.y) : 0.0;
    c *= ExposureClamp.x;

    float brightness = max(c.r, max(c.g, c.b));
    float soft = clamp(brightness - ThresholdParams.y, 0.0, ThresholdParams.z);
    soft = soft * soft * ThresholdParams.w;
    float contribution = max(soft, brightness - ThresholdParams.x) / max(brightness, 1e-5);
    return c * contribution;
}

float KarisWeight(float3 c)
{
    float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    return rcp(1.0 + luma);
}
