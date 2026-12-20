#include "directional.hlsli"
#include "directional-shadow.hlsli"
#include "multi-light.hlsli"
#include "pbr-vertex.hlsli"
#include "skin-shading.hlsli"

cbuffer MaterialParams : register(b2)
{
    float SssStrength;
    float CurvatureScale;
    float OilLobeWeight;
    float OilRoughnessScale;
    float TransmissionStrength;
    float SheenStrength;
    float SheenRoughness;
    float DetailNormalScale;
    float DetailTiling;
    float RoughnessMultiplier;
    float DebugViewMode;
    float Pad0;
    float3 BaseTint;
    float Pad1;
};

Texture2D BaseTexture : register(t0);
Texture2D NormalMap : register(t1);
Texture2D RoughnessMap : register(t3);
Texture2D AmbientOcclusionMap : register(t8);
Texture2D SkinSssLut : register(t12);
Texture2D DetailNormalMap : register(t13);
Texture2D ThicknessMap : register(t14);
Texture2D CavityMap : register(t15);
SamplerState BaseSampler : register(s0);

float3 DecodeNormalSample(float3 raw)
{
    return raw * 2.0 - 1.0;
}

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    const float2 uv = input.uv0;
    const float3 baseColor = BaseTexture.Sample(BaseSampler, uv).rgb * BaseTint;
    const float roughness = clamp(RoughnessMap.Sample(BaseSampler, uv).r * RoughnessMultiplier, 0.08, 0.98);
    const float ao = saturate(AmbientOcclusionMap.Sample(BaseSampler, uv).r);
    const float thickness = saturate(ThicknessMap.Sample(BaseSampler, uv).r);
    const float cavity = saturate(CavityMap.Sample(BaseSampler, uv).r);

    const float3 geomN = SkinSafeNormalize(input.normal);
    float3 detailNWorld = geomN;
    float3 tangentN = float3(0.0, 0.0, 1.0);

    if (abs(input.tangent.w) > 0.5)
    {
        float3 T = SkinSafeNormalize(input.tangent.xyz - geomN * dot(geomN, input.tangent.xyz));
        if (dot(T, T) > 0.5)
        {
            float3 B = cross(geomN, T) * sign(input.tangent.w);
            float3 baseTS = DecodeNormalSample(NormalMap.Sample(BaseSampler, uv).xyz);
            baseTS.z = max(baseTS.z, 0.05);

            // Fade micro-pore detail smoothly with camera distance to reduce aliasing without TAA.
            float camDist = length(CameraPosition - input.worldPosition);
            float detailFade = 1.0 - smoothstep(0.65, 2.2, camDist);
            float3 poreTS = DecodeNormalSample(DetailNormalMap.Sample(BaseSampler, uv * DetailTiling).xyz);
            poreTS.xy *= (DetailNormalScale * detailFade);
            poreTS = SkinSafeNormalize(poreTS);

            tangentN = ReorientedNormalMap(SkinSafeNormalize(baseTS), poreTS);
            detailNWorld = SkinSafeNormalize(T * tangentN.x + B * tangentN.y + geomN * tangentN.z);
        }
    }

    const float3 V = SkinSafeNormalize(CameraPosition - input.worldPosition);
    const float dN = length(fwidth(geomN));
    const float dP = max(length(fwidth(input.worldPosition)), 1e-4);
    const float curvature = saturate((dN / dP) * 0.045 * CurvatureScale + thickness * 0.25);

    const uint lightCount = (uint)clamp(round(PortraitLightCount), 0.0, 4.0);
    float3 sumDiffuse = 0.0;
    float3 sumSpecular = 0.0;
    float3 sumTransmission = 0.0;
    float3 sumSheen = 0.0;
    float keyShadow = 1.0;

    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        if (i >= lightCount)
            break;
        PortraitLightSample ls = EvaluatePortraitLight(i, input.worldPosition);
        float shadowVis = (i == 0u)
            ? DirectionalShadowVisibility(input.worldPosition, geomN, ls.L)
            : 1.0;
        if (i == 0u)
            keyShadow = shadowVis;
        float lightRough = AreaLightRoughness(roughness, ls.angularRadius);
        SkinLightTerms terms = EvaluateSkinDirectLight(
            baseColor, geomN, detailNWorld, V, ls.L, ls.radiance,
            lightRough, cavity, thickness, curvature, shadowVis,
            OilLobeWeight, OilRoughnessScale, SssStrength,
            TransmissionStrength, SheenStrength, SheenRoughness, SkinSssLut);
        sumDiffuse += terms.diffuse;
        sumSpecular += terms.specular;
        sumTransmission += terms.transmission;
        sumSheen += terms.sheen;
    }

    float3 indirect = EvaluateSkinIndirect(
        baseColor, geomN, detailNWorld, V, roughness, ao, cavity,
        OilLobeWeight, OilRoughnessScale, SheenStrength, SheenRoughness);

    float3 finalColor = indirect + sumDiffuse + sumSpecular + sumTransmission + sumSheen;

    const int debugMode = (int)round(DebugViewMode);
    if (debugMode == 1) finalColor = baseColor;
    else if (debugMode == 2) finalColor = detailNWorld * 0.5 + 0.5;
    else if (debugMode == 3) finalColor = roughness.xxx;
    else if (debugMode == 4) finalColor = (ao * cavity).xxx;
    else if (debugMode == 5) finalColor = thickness.xxx;
    else if (debugMode == 6) finalColor = sumDiffuse + sumTransmission;
    else if (debugMode == 7) finalColor = sumSpecular + sumSheen;
    else if (debugMode == 8) finalColor = keyShadow.xxx;

    return float4(finalColor, 1.0);
}
