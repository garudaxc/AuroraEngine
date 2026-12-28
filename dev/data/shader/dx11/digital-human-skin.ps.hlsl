#include "directional.hlsli"
#include "directional-shadow.hlsli"
#include "view-lights.hlsli"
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
    float PackedDetail;
    float3 BaseTint;
    float DiffusionMip;
};

Texture2D BaseTexture : register(t0);
Texture2D NormalMap : register(t1);
Texture2D RoughnessMap : register(t3);
Texture2D AmbientOcclusionMap : register(t8);
Texture2D SkinSssLut : register(t2);
Texture2D DetailNormalMap : register(t7);
Texture2D ThicknessMap : register(t14);
Texture2D CavityMap : register(t15);
SamplerState BaseSampler : register(s0);

float3 DecodeNormalSample(float3 raw)
{
    return raw * 2.0 - 1.0;
}

// DX11 also packs this shader for ps_4_0, which has no CalculateLevelOfDetail.
float SkinMipLevel(Texture2D tex, float2 uv)
{
    uint width, height;
    tex.GetDimensions(width, height);
    float2 dx = ddx(uv) * float2(width, height);
    float2 dy = ddy(uv) * float2(width, height);
    return 0.5 * log2(max(1.0, max(dot(dx, dx), dot(dy, dy))));
}

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    const float2 uv = input.uv0;
    float3 baseColor = BaseTexture.Sample(BaseSampler, uv).rgb * BaseTint;
    const float2 lobes = RoughnessMap.Sample(BaseSampler, uv).rg;
    const float4 pores = DetailNormalMap.Sample(BaseSampler, uv * DetailTiling);
    const float roughness = clamp(lobes.r * RoughnessMultiplier +
        (0.5 - pores.a) * 0.12 * PackedDetail, 0.08, 0.98);
    const float oilScale = lerp(OilRoughnessScale, clamp(lobes.g / roughness, 0.12, 1.0), PackedDetail);
    float ao = saturate(AmbientOcclusionMap.Sample(BaseSampler, uv).r);
    // Diffuse transport smooths pigment and AO across pores. Retain full-resolution
    // normals, cavity and lobe widths for the surface highlights.
    if (DiffusionMip > 0.0)
    {
        float pigmentLod = max(SkinMipLevel(BaseTexture, uv), DiffusionMip);
        float aoLod = max(SkinMipLevel(AmbientOcclusionMap, uv), DiffusionMip - 1.0);
        float3 pigment = BaseTexture.SampleLevel(BaseSampler, uv, pigmentLod).rgb * BaseTint;
        float occ = AmbientOcclusionMap.SampleLevel(BaseSampler, uv, aoLod).r;
        float3 spread = saturate(SssStrength * float3(0.87, 0.77, 0.7));
        baseColor = lerp(baseColor, pigment, spread);
        ao = lerp(ao, occ, spread.g);
    }
    const float thickness = saturate(ThicknessMap.Sample(BaseSampler, uv).r);
    const float2 masks = saturate(CavityMap.Sample(BaseSampler, uv).rg);
    // Keep high-frequency cavity variations out of the diffuse response.
    const float cavity = lerp(masks.r, lerp(0.55, 0.95, masks.r), PackedDetail);
    const float scattering = SssStrength * lerp(1.0, masks.g, PackedDetail);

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
            float3 poreTS = DecodeNormalSample(pores.xyz);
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

    float3 sumDiffuse = 0.0;
    float3 sumSpecular = 0.0;
    float3 sumTransmission = 0.0;
    float3 sumSheen = 0.0;
    float keyShadow = 1.0;

    ViewLightIterator it = BeginViewLights(input.worldPosition - CameraPosition, input.position.xy);
    const float sunVisibility = ViewHasSun() ? DirectionalShadowVisibility(input.worldPosition, geomN, PortraitLightDirRadius0.xyz) : 1.0;
    PortraitLightSample ls;
    float shadowVis;
    bool firstGlobal;
    [loop] while (NextViewLight(it, input.worldPosition, CameraPosition, geomN, sunVisibility, ls, shadowVis, firstGlobal))
    {
        keyShadow = min(keyShadow, shadowVis);
        float lightRough = AreaLightRoughness(roughness, ls.angularRadius);
        SkinLightTerms terms = EvaluateSkinDirectLight(
            baseColor, geomN, detailNWorld, V, ls.L, ls.radiance,
            lightRough, cavity, thickness, curvature, shadowVis,
            OilLobeWeight, oilScale, scattering,
            TransmissionStrength, SheenStrength, SheenRoughness, SkinSssLut);
        sumDiffuse += terms.diffuse;
        sumSpecular += terms.specular;
        sumTransmission += terms.transmission;
        sumSheen += terms.sheen;
    }

    float3 indirect = EvaluateSkinIndirect(
        baseColor, geomN, detailNWorld, V, roughness, ao, cavity,
        OilLobeWeight, oilScale, SheenStrength, SheenRoughness);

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
