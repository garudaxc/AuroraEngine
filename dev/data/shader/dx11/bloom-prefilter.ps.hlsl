cbuffer ViewParams_BloomPrefilter : register(b0)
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

void AccumulateKaris(float3 c, float spatialWeight, inout float3 sumColor, inout float sumWeight)
{
    float w = spatialWeight * KarisWeight(c);
    sumColor += c * w;
    sumWeight += w;
}

float4 Main(float4 position : SV_POSITION) : SV_TARGET
{
    float2 vpUv = position.xy * TargetAndSourceInvSize.xy;
    float2 srcPixel = lerp(ViewportPixels.xy, ViewportPixels.zw, vpUv);

    float3 a = SampleTap(srcPixel, float2(-2.0, -2.0));
    float3 b = SampleTap(srcPixel, float2( 0.0, -2.0));
    float3 c = SampleTap(srcPixel, float2( 2.0, -2.0));
    float3 d = SampleTap(srcPixel, float2(-2.0,  0.0));
    float3 e = SampleTap(srcPixel, float2( 0.0,  0.0));
    float3 f = SampleTap(srcPixel, float2( 2.0,  0.0));
    float3 g = SampleTap(srcPixel, float2(-2.0,  2.0));
    float3 h = SampleTap(srcPixel, float2( 0.0,  2.0));
    float3 i = SampleTap(srcPixel, float2( 2.0,  2.0));

    float3 j = SampleTap(srcPixel, float2(-1.0, -1.0));
    float3 k = SampleTap(srcPixel, float2( 1.0, -1.0));
    float3 l = SampleTap(srcPixel, float2(-1.0,  1.0));
    float3 m = SampleTap(srcPixel, float2( 1.0,  1.0));

    float3 result;
    if (ExposureClamp.z > 0.5)
    {
        float3 sumColor = 0.0;
        float sumWeight = 0.0;
        AccumulateKaris(e, 0.125,   sumColor, sumWeight);
        AccumulateKaris(a, 0.03125, sumColor, sumWeight);
        AccumulateKaris(c, 0.03125, sumColor, sumWeight);
        AccumulateKaris(g, 0.03125, sumColor, sumWeight);
        AccumulateKaris(i, 0.03125, sumColor, sumWeight);
        AccumulateKaris(b, 0.0625,  sumColor, sumWeight);
        AccumulateKaris(d, 0.0625,  sumColor, sumWeight);
        AccumulateKaris(f, 0.0625,  sumColor, sumWeight);
        AccumulateKaris(h, 0.0625,  sumColor, sumWeight);
        AccumulateKaris(j, 0.125,   sumColor, sumWeight);
        AccumulateKaris(k, 0.125,   sumColor, sumWeight);
        AccumulateKaris(l, 0.125,   sumColor, sumWeight);
        AccumulateKaris(m, 0.125,   sumColor, sumWeight);
        result = sumColor / max(sumWeight, 1e-5);
    }
    else
    {
        result = e * 0.125
            + (a + c + g + i) * 0.03125
            + (b + d + f + h) * 0.0625
            + (j + k + l + m) * 0.125;
    }

    return float4(max(result, 0.0), 1.0);
}
