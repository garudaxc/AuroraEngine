#include "aerial-sampling.hlsli"
Texture2D Density : register(t0);
Texture2D ParticleAerial : register(t1);
SamplerState DensitySampler : register(s0);
cbuffer MaterialParams : register(b0)
{
    float4 appearance; // strength, use density texture, slices, inverse far corner
    float4 aerialView; // inverse viewport size and tan(half fov)
};

float4 Main(float4 position : SV_POSITION, float2 centerUV : TEXCOORD0, float4 color : COLOR0) : SV_TARGET
{
    float edge = saturate(1 - dot(centerUV, centerUV));
    float shape = edge * edge;
    if (appearance.y > 0.5)
        shape *= 0.25 + 0.75 * Density.Sample(DensitySampler, centerUV * 0.5 + 0.5).r;
    float coverage = shape * color.a * appearance.x;
    // Additive billboards have no surface coverage. Only their emission
    // loses energy along the ray. In-scatter is already in the background.
    [branch] if (appearance.z > 0)
    {
        float2 uv = saturate(position.xy * aerialView.xy);
        float2 slope = (2*uv-1)*aerialView.zw;
        float distance = sqrt(1+dot(slope,slope)) / max(position.w,1e-8);
        float n = appearance.z;
        float slice = sqrt(saturate(distance*appearance.w))*(n-1);
        float2 a = AtmoAerialUV(uv,floor(slice),n)+float2(0,0.5);
        float2 b = AtmoAerialUV(uv,min(n-1,floor(slice)+1),n)+float2(0,0.5);
        color.rgb *= lerp(ParticleAerial.SampleLevel(DensitySampler,a,0).rgb,
                          ParticleAerial.SampleLevel(DensitySampler,b,0).rgb,frac(slice));
    }
    return float4(color.rgb * coverage, coverage);
}
