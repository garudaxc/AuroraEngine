#ifndef GA_VISUALIZATION_HLSLI
#define GA_VISUALIZATION_HLSLI

cbuffer ViewParams_Visualization : register(b7)
{
    float RenderVizMode;
};

float3 EvaluateWalkableSlopeColor(float3 worldNormal)
{
    const float nz = saturate(worldNormal.z);
    // Green <= 30 deg (nz >= 0.866), Yellow ~ 45 deg (nz ~= 0.707), Red > 45 deg (steep / sliding)
    if (nz >= 0.866)
        return float3(0.14, 0.78, 0.24);
    if (nz >= 0.707)
    {
        const float t = saturate((0.866 - nz) / (0.866 - 0.707));
        return lerp(float3(0.14, 0.78, 0.24), float3(0.95, 0.82, 0.12), t);
    }
    const float t = saturate((0.707 - nz) / 0.25);
    return lerp(float3(0.95, 0.45, 0.10), float3(0.88, 0.10, 0.10), t);
}

float3 EvaluateTerrainLodColor(float lodLevel)
{
    const int lod = (int)(lodLevel + 0.5);
    if (lod <= 0) return float3(0.12, 0.78, 0.35);
    if (lod == 1) return float3(0.16, 0.62, 0.92);
    if (lod == 2) return float3(0.95, 0.78, 0.16);
    if (lod == 3) return float3(0.95, 0.42, 0.12);
    if (lod == 4) return float3(0.85, 0.16, 0.45);
    return float3(0.62, 0.24, 0.88);
}

float3 SelectVisualizationColor(float3 litFogged, float3 baseColor, float3 worldNormal,
    float metallic, float roughness, float materialAo, float rtao, float combinedAo,
    float3 emissive, float3 directLight, float3 indirectLight, float shadowVisibility)
{
    const int mode = (int)(RenderVizMode + 0.5);
    [branch]
    if (mode == 0) return litFogged;
    if (mode == 1) return saturate(baseColor);
    if (mode == 2) return saturate(worldNormal * 0.5 + 0.5);
    if (mode == 3) return saturate(metallic).xxx;
    if (mode == 4) return saturate(roughness).xxx;
    if (mode == 5) return saturate(materialAo).xxx;
    if (mode == 6) return saturate(rtao).xxx;
    if (mode == 7) return saturate(combinedAo).xxx;
    if (mode == 8) return max(emissive, 0.0);
    if (mode == 9) return max(directLight, 0.0);
    if (mode == 10) return max(indirectLight, 0.0);
    if (mode == 11) return saturate(shadowVisibility).xxx;
    if (mode == 12) return EvaluateWalkableSlopeColor(worldNormal);
    if (mode == 13) return float3(0.25, 0.25, 0.28);
    if (mode == 14) return float3(0.25, 0.25, 0.28);
    return litFogged;
}

float3 SelectModelVisualizationColor(float3 litFogged, float3 baseColor, float3 worldNormal,
    float metallic, float roughness, float materialAo, float rtao, float combinedAo,
    float3 emissive, float3 directLight, float3 indirectLight, float shadowVisibility, float lodLevel)
{
    const int mode = (int)(RenderVizMode + 0.5);
    if (mode == 14)
        return EvaluateTerrainLodColor(lodLevel);
    return SelectVisualizationColor(litFogged, baseColor, worldNormal, metallic, roughness,
        materialAo, rtao, combinedAo, emissive, directLight, indirectLight, shadowVisibility);
}

float3 SelectTerrainVisualizationColor(float3 litFogged, float3 baseColor, float3 worldNormal,
    float metallic, float roughness, float materialAo, float rtao, float combinedAo,
    float3 emissive, float3 directLight, float3 indirectLight, float shadowVisibility, float lodLevel)
{
    const int mode = (int)(RenderVizMode + 0.5);
    if (mode == 13 || mode == 14)
        return EvaluateTerrainLodColor(lodLevel);
    return SelectVisualizationColor(litFogged, baseColor, worldNormal, metallic, roughness,
        materialAo, rtao, combinedAo, emissive, directLight, indirectLight, shadowVisibility);
}

#endif
