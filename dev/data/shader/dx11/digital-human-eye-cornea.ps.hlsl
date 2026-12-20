#include "directional.hlsli"
#include "multi-light.hlsli"
#include "pbr-vertex.hlsli"
#include "eye-shading.hlsli"

cbuffer MaterialParams : register(b2)
{
    float Roughness;
    float ReflectionStrength;
    float CatchlightStrength;
    float Pad0;
};

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    const float3 N = EyeSafeNormalize(input.normal);
    const float3 V = EyeSafeNormalize(CameraPosition - input.worldPosition);
    const float ndotv = saturate(dot(N, V));

    const uint lightCount = (uint)clamp(round(PortraitLightCount), 0.0, 4.0);
    float3 directSpec = 0.0;
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        if (i >= lightCount)
            break;
        PortraitLightSample ls = EvaluatePortraitLight(i, input.worldPosition);
        // Slightly widen specular roughness by sphere light radius to form crisp softbox catchlights.
        float r = clamp(Roughness + ls.angularRadius * 0.14, 0.015, 0.25);
        directSpec += EvaluateCorneaSpecular(N, V, ls.L, ls.radiance, r) * CatchlightStrength;
    }

    float3 brdf = SampleBrdfLut(ndotv, clamp(Roughness, 0.015, 0.25));
    float fresnel = CorneaF0 + (1.0 - CorneaF0) * pow(1.0 - ndotv, 5.0);
    float3 envSpec = SampleSpecularEnvironment(reflect(-V, N), clamp(Roughness, 0.015, 0.25)) *
        (CorneaF0 * brdf.x + brdf.y) * ReflectionStrength;

    // Premultiplied alpha: specular catchlights add cleanly over recessed iris without attenuation.
    float3 outRgb = directSpec + envSpec;
    float outAlpha = saturate(fresnel * 0.65);
    return float4(outRgb, outAlpha);
}
