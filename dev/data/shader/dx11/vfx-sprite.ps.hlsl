#include "aerial-sampling.hlsli"

Texture2D Mask : register(t0);
Texture2D Aerial : register(t1);
SamplerState LinearClamp : register(s0);
cbuffer MaterialParams : register(b0)
{
    float4 atlas;       // Columns, rows, U and V scroll (cycles/s).
    float4 sampling;    // Half texel, channel (0=disc, 1..4=rgba components, 5=color), sRGB.
    float4 atmosphere;  // Slices, inverse far corner, additive, reserved.
    float4 aerialView;
};

float3 LinearRGB(float3 rgb)
{
    return lerp(rgb / 12.92, pow((rgb + 0.055) / 1.055, 2.4), step(0.04045, rgb));
}

float4 Main(float4 position : SV_POSITION, float2 uvLocal : TEXCOORD0,
    float4 color : COLOR0, float dissolve : TEXCOORD1, nointerpolation float2 age : TEXCOORD2) : SV_TARGET
{
    float2 local = uvLocal;
    float coverage;
    if (sampling.z == 0)
    {
        float2 d = local * 2 - 1;
        float edge = saturate(1 - dot(d, d));
        coverage = edge * edge;
    }
    else
    {
        float cells = atlas.x * atlas.y;
        float frame = min(cells-1, floor(age.y * cells));
        float row = floor(frame / atlas.x);
        float2 cell = float2(frame - atlas.x * row, row);
        local = frac(local + age.x * atlas.zw);
        // Clamp inside each cell to prevent linear filtering across adjacent frames.
        float2 uv = cell / atlas.xy + clamp(local / atlas.xy, sampling.xy, 1 / atlas.xy - sampling.xy);
        float4 texel = Mask.SampleLevel(LinearClamp, uv, 0);
        if (sampling.z == 5)
        {
            color.rgb *= sampling.w > 0 ? LinearRGB(texel.rgb) : texel.rgb;
            coverage = texel.a;
        }
        else
            coverage = texel[(int)sampling.z - 1];
    }
    coverage = saturate((coverage - dissolve) / max(1 - dissolve, 1e-5));
    float alpha = saturate(coverage * color.a);

    [branch] if (atmosphere.x > 0)
    {
        float2 uv = saturate(position.xy * aerialView.xy);
        float2 slope = (2*uv-1) * aerialView.zw;
        float distance = sqrt(1 + dot(slope,slope)) / max(position.w,1e-8);
        float n = atmosphere.x;
        float slice = sqrt(saturate(distance * atmosphere.y)) * (n-1);
        float2 a = AtmoAerialUV(uv, floor(slice), n);
        float2 b = AtmoAerialUV(uv, min(n-1, floor(slice)+1), n);
        color.rgb *= lerp(Aerial.SampleLevel(LinearClamp, a+float2(0,0.5), 0).rgb,
                          Aerial.SampleLevel(LinearClamp, b+float2(0,0.5), 0).rgb, frac(slice));
        // A covered surface replaces the corresponding in-scatter in the background.
        if (atmosphere.z == 0)
            color.rgb += lerp(Aerial.SampleLevel(LinearClamp, a, 0).rgb,
                              Aerial.SampleLevel(LinearClamp, b, 0).rgb, frac(slice));
    }
    return float4(color.rgb * alpha, alpha);
}
