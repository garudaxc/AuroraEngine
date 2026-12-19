#include "display.hlsli"

cbuffer ViewParams_Display : register(b0)
{
    float ExposureEV;
    float BloomIntensity;
    float4 ViewportPixels;
    float3 BloomTint;
    float DisplayOutputMode;
};

Texture2D SceneColor : register(t0);
Texture2D BloomColor : register(t1);
SamplerState BloomSampler : register(s0);

float3 AcesFilmic(float3 color)
{
    const float3x3 inputMat = float3x3(
        0.59719, 0.35458, 0.04823,
        0.07600, 0.90834, 0.01566,
        0.02840, 0.13383, 0.83777
    );
    const float3x3 outputMat = float3x3(
         1.60475, -0.53108, -0.07367,
        -0.10208,  1.10813, -0.00605,
        -0.00327, -0.07276,  1.07602
    );
    float3 v = mul(inputMat, max(color, 0.0));
    float3 a = v * (v + 0.0245786) - 0.000090537;
    float3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
    return saturate(mul(outputMat, a / b));
}

float3 SanitizeNonNegative(float3 c, float upper)
{
    c.r = isfinite(c.r) ? clamp(c.r, 0.0, upper) : 0.0;
    c.g = isfinite(c.g) ? clamp(c.g, 0.0, upper) : 0.0;
    c.b = isfinite(c.b) ? clamp(c.b, 0.0, upper) : 0.0;
    return c;
}

float4 Main(float4 position : SV_POSITION) : SV_TARGET
{
    float4 scene = SceneColor.Load(int3(int2(position.xy), 0));

    float3 bloom = 0.0;
    if (BloomIntensity > 0.0)
    {
        float2 vpSize = max(ViewportPixels.zw - ViewportPixels.xy, 1.0);
        float2 bloomUv = saturate((position.xy - ViewportPixels.xy) / vpSize);
        float3 sampled = SanitizeNonNegative(BloomColor.SampleLevel(BloomSampler, bloomUv, 0.0).rgb, 65504.0);
        bloom = sampled * max(BloomTint, 0.0) * BloomIntensity;
    }

    if (scene.a < 0.5)
    {
        if (DisplayOutputMode > 0.5)
            clip(-1.0);
        float3 halo = EncodeDisplay(AcesFilmic(bloom)).rgb;
        clip(max(halo.r, max(halo.g, halo.b)) - (0.5 / 255.0));
        return float4(halo, 0.0);
    }

    float3 linearScene = SanitizeNonNegative(scene.rgb, 65504.0);
    if (DisplayOutputMode > 1.5)
        return float4(saturate(linearScene), 1.0);
    if (DisplayOutputMode > 0.5)
        return EncodeDisplay(saturate(linearScene));
    float3 exposed = linearScene * exp2(ExposureEV);
    return EncodeDisplay(AcesFilmic(exposed + bloom));
}
