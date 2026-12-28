#include "display.hlsli"

cbuffer ViewParams_Display : register(b0)
{
    float ExposureEV;
    float BloomIntensity;
    float4 ViewportPixels;
    float3 BloomTint;
    float DisplayOutputMode;
    float4 GradeParams; // contrast and saturation deltas, vignette strength and softness
    float BypassAces;
    float ResolveCoverage;
    float3 GradeLift;
    float3 GradeGainDelta; // A zero-filled binding must preserve scene radiance.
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

float3 Finish(float3 color, float2 pixel)
{
    if (GradeParams.x != 0.0)
    {
        // Work in log luminance to avoid clipping highlights or shifting skin hues.
        float grey = max(dot(color, float3(0.2126, 0.7152, 0.0722)), 1e-6);
        color *= exp2(log2(grey / 0.18) * GradeParams.x);
    }
    if (GradeParams.y != 0.0)
    {
        float grey = dot(color, float3(0.2126, 0.7152, 0.0722));
        color = max(0.0, color + (color - grey) * GradeParams.y);
    }
    if (GradeParams.z > 0.0)
    {
        float2 uv = (pixel - ViewportPixels.xy) / max(1.0, ViewportPixels.zw - ViewportPixels.xy);
        float2 d = (uv - 0.5) * (3.0 * GradeParams.z);
        color *= pow(saturate(1.0 - dot(d, d)), GradeParams.w * 5.0);
    }
    color *= 1.0 + GradeGainDelta;
    float3 mapped = BypassAces > 0.5 ? saturate(color) : AcesFilmic(color);
    return EncodeDisplay(lerp(GradeLift, 1.0.xxx, mapped)).rgb;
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

    if (ResolveCoverage > 0.5)
    {
        // On a clear background the HDR input is premultiplied. Preserve subpixel
        // coverage through the nonlinear transform, including bloom outside the edge.
        float a = saturate(scene.a);
        float3 layer = SanitizeNonNegative(scene.rgb / max(a, 1e-5), 65504.0);
        float3 lit = Finish(layer * exp2(ExposureEV) + bloom, position.xy);
        return float4(lerp(Finish(bloom, position.xy), lit, a), a);
    }

    if (scene.a < 0.5)
    {
        if (DisplayOutputMode > 0.5)
            clip(-1.0);
        float3 halo = Finish(bloom, position.xy);
        clip(max(halo.r, max(halo.g, halo.b)) - (0.5 / 255.0));
        return float4(halo, 0.0);
    }

    float3 linearScene = SanitizeNonNegative(scene.rgb, 65504.0);
    if (DisplayOutputMode > 1.5)
        return float4(saturate(linearScene), 1.0);
    if (DisplayOutputMode > 0.5)
        return EncodeDisplay(saturate(linearScene));
    float3 exposed = linearScene * exp2(ExposureEV);
    return float4(Finish(exposed + bloom, position.xy), 1.0);
}
