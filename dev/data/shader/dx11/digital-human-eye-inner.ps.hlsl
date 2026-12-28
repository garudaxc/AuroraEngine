#include "directional.hlsli"
#include "directional-shadow.hlsli"
#include "view-lights.hlsli"
#include "pbr-vertex.hlsli"
#include "eye-shading.hlsli"

cbuffer MaterialParams : register(b2)
{
    float RefractionDepth;
    float PupilScale;
    float IrisRadius;
    float CausticsStrength;
    float ScleraSssWrap;
    float IrisBrightness;
    float EyelidShadowStrength;
    float DebugViewMode;
    float IntegratedCornea;
    float EyeRoughness;
    float EyeReflection;
};

Texture2D BaseTexture : register(t0);
Texture2D NormalMap : register(t1);
Texture2D IrisHeightMap : register(t2);
Texture2D EyelidAoMap : register(t7);
SamplerState BaseSampler : register(s0);

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    const float2 uv = input.uv0;
    const float3 geomN = EyeSafeNormalize(input.normal);
    float3 T = float3(1.0, 0.0, 0.0);
    float3 B = float3(0.0, 1.0, 0.0);
    float3 N = geomN;
    if (abs(input.tangent.w) > 0.5)
    {
        T = EyeSafeNormalize(input.tangent.xyz - geomN * dot(geomN, input.tangent.xyz));
        B = cross(geomN, T) * sign(input.tangent.w);
        float3 nTS = NormalMap.Sample(BaseSampler, uv).xyz * 2.0 - 1.0;
        N = EyeSafeNormalize(T * nTS.x + B * nTS.y + geomN * max(nTS.z, 0.1));
    }

    const float3 V = EyeSafeNormalize(CameraPosition - input.worldPosition);
    const float3 viewTS = EyeSafeNormalize(float3(dot(V, T), dot(V, B), max(dot(V, geomN), 0.05)));

    const float3 irisData = IrisHeightMap.Sample(BaseSampler, uv).rgb;
    const float irisHeight = irisData.x * (IntegratedCornea > 0 ? irisData.y : 1.0);
    const float2 refractedUv = ParallaxCorneaRefract(uv, viewTS, irisHeight, RefractionDepth);
    const float2 finalUv = ScalePupilUv(refractedUv, PupilScale, IrisRadius);

    const float distFromCenter = length(finalUv - float2(0.5, 0.5));
    const float irisMask = IntegratedCornea > 0 ? irisData.y : 1.0 - smoothstep(IrisRadius * 0.90, IrisRadius * 1.06, distFromCenter);
    const float limbus = 1.0 - 0.55 * exp(-pow((distFromCenter - IrisRadius * 0.96) * 28.0, 2.0));

    float3 albedo = BaseTexture.Sample(BaseSampler, finalUv).rgb * limbus;
    albedo = lerp(albedo, albedo * IrisBrightness, irisMask);
    const float eyelidAo = lerp(1.0, saturate(EyelidAoMap.Sample(BaseSampler, uv).r), EyelidShadowStrength);

    float3 cornea = 0.0;
    float3 direct = 0.0;
    float3 caustics = 0.0;
    ViewLightIterator it = BeginViewLights(input.worldPosition - CameraPosition, input.position.xy);
    const float sunVisibility = ViewHasSun() ? DirectionalShadowVisibility(input.worldPosition, geomN, PortraitLightDirRadius0.xyz) : 1.0;
    PortraitLightSample ls;
    float shadowVis;
    bool firstGlobal;
    [loop] while (NextViewLight(it, input.worldPosition, CameraPosition, geomN, sunVisibility, ls, shadowVis, firstGlobal))
    {
        if (IntegratedCornea > 0.0)
        {
            float r = clamp(EyeRoughness + ls.angularRadius * 0.14, 0.025, 0.35);
            cornea += EvaluateCorneaSpecular(N, V, ls.L, ls.radiance, r) * shadowVis * IntegratedCornea;
        }
        float ndotl = dot(N, ls.L);
        float scleraDiff = saturate((ndotl + ScleraSssWrap) / (1.0 + ScleraSssWrap));
        float irisDiff = saturate((ndotl + 0.15) / 1.15);
        float diff = lerp(scleraDiff, irisDiff, irisMask);
        float3 tint = lerp(float3(1.0, 0.92, 0.88), float3(1.0, 1.0, 1.0), saturate(ndotl * 2.0 + 0.5));
        direct += (albedo / EyePi) * diff * tint * ls.radiance * lerp(0.28, 1.0, shadowVis);

        float3 lightTS = EyeSafeNormalize(float3(dot(ls.L, T), dot(ls.L, B), dot(ls.L, geomN)));
        float caust = EyeIrisCaustics(finalUv, lightTS, irisMask, IrisRadius);
        caustics += albedo * caust * CausticsStrength * ls.radiance * shadowVis * 0.35;
    }

    float3 indirect = albedo * SampleDiffuseEnvironment(N) * lerp(0.95, 1.15, irisMask);
    float3 color = (direct + indirect + caustics) * eyelidAo;

    if (IntegratedCornea > 0.0)
    {
        const float nv = saturate(dot(N, V));
        const float3 split = SampleBrdfLut(nv, EyeRoughness);
        cornea += SampleSpecularEnvironment(reflect(-V, N), EyeRoughness) *
            (CorneaF0 * split.x + split.y) * EyeReflection;
        color += cornea * irisData.z * sqrt(eyelidAo);
    }

    const int debugMode = (int)round(DebugViewMode);
    if (debugMode == 1) color = albedo;
    else if (debugMode == 2) color = N * 0.5 + 0.5;
    else if (debugMode == 4) color = eyelidAo.xxx;

    return float4(color, 1.0);
}
