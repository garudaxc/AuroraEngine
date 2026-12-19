#ifndef GA_VISUALIZATION_HLSLI
#define GA_VISUALIZATION_HLSLI

cbuffer ViewParams_Visualization : register(b7)
{
    float RenderVizMode;
};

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
    return litFogged;
}

#endif
