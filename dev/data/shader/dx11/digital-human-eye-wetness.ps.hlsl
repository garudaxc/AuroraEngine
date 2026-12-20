#include "directional.hlsli"
#include "multi-light.hlsli"
#include "pbr-vertex.hlsli"
#include "eye-shading.hlsli"

cbuffer MaterialParams : register(b2)
{
    float Roughness;
    float Opacity;
    float Intensity;
    float Pad0;
};

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    const float3 N = EyeSafeNormalize(input.normal);
    const float3 V = EyeSafeNormalize(CameraPosition - input.worldPosition);
    const float edgeFade = sin(saturate(input.uv0.x) * EyePi) * sin(saturate(input.uv0.y) * EyePi);
    const float mask = saturate(edgeFade * 1.65) * Opacity;

    const uint lightCount = (uint)clamp(round(PortraitLightCount), 0.0, 4.0);
    float3 spec = 0.0;
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        if (i >= lightCount)
            break;
        PortraitLightSample ls = EvaluatePortraitLight(i, input.worldPosition);
        float r = clamp(Roughness + ls.angularRadius * 0.12, 0.02, 0.35);
        spec += EvaluateCorneaSpecular(N, V, ls.L, ls.radiance, r) * Intensity;
    }

    float3 envSpec = SampleSpecularEnvironment(reflect(-V, N), clamp(Roughness, 0.02, 0.35)) * 0.04 * Intensity;
    return float4((spec + envSpec) * mask, mask * 0.12);
}
