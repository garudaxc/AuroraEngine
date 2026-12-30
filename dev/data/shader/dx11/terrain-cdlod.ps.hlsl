#define GA_PHYSICAL_SKY 1
#include "directional.hlsli"
#include "multi-light.hlsli"
#include "pbr-lighting.hlsli"
#include "fog.hlsli"
#include "rtao.hlsli"
#include "rt-shadow.hlsli"
#include "visualization.hlsli"
// The terrain array occupies t5. Terrain uses its own directional caster path.
#define GA_NO_LOCAL_SHADOWS
#include "clustered-lighting.hlsli"
#include "terrain-common.hlsli"

Texture2D TerrainSplatMap : register(t1);
Texture2DArray LayerAlbedoArray : register(t2);
Texture2DArray LayerNormalArray : register(t3);
Texture2DArray LayerOrmArray : register(t5);
Texture2DArray LayerHeightArray : register(t7);
Texture2D MacroVariationMap : register(t8);

SamplerState TerrainWrapSampler : register(s2);

cbuffer MaterialParams : register(b2)
{
    float4 LayerTileScales;       // 1.0 / tileSizeM for layers 0..3
    float4 LayerHeightContrasts;  // height blend contrast per layer
    float4 LayerTriplanarMask;    // 1.0 if triplanar enabled on layer, else 0.0
    float4 TriplanarSlopeParams;  // x = cos(minSlopeDeg), y = cos(maxSlopeDeg), z = disableShadowReceive, w = macroTintStrength
    float4 MacroParams;           // x = 1/nearScaleM, y = 1/farScaleM, z = macroRoughnessStrength, w = heightBlendStrength
};

float3 DecodeTerrainNormalXY(float2 encoded)
{
    float2 xy = encoded * 2.0 - 1.0;
    float z = sqrt(saturate(1.0 - dot(xy, xy)));
    return float3(xy, z);
}

void SampleLayerPlanar(float slice, float2 uv, float3 T, float3 B, float3 N,
    out float3 outAlbedo, out float3 outWorldNormal, out float3 outOrm)
{
    outAlbedo = LayerAlbedoArray.Sample(TerrainWrapSampler, float3(uv, slice)).rgb;
    float3 tn = DecodeTerrainNormalXY(LayerNormalArray.Sample(TerrainWrapSampler, float3(uv, slice)).xy);
    outWorldNormal = NormalizeOrZero(T * tn.x + B * tn.y + N * tn.z);
    outOrm = LayerOrmArray.Sample(TerrainWrapSampler, float3(uv, slice)).rgb;
}

void SampleLayerTriplanar(float slice, float3 worldPos, float tileScale, float3 macroN,
    out float3 outAlbedo, out float3 outWorldNormal, out float3 outOrm)
{
    float3 triW = pow(abs(macroN), 4.0);
    triW /= max(triW.x + triW.y + triW.z, 1e-5);

    float2 uvX = worldPos.yz * tileScale;
    float2 uvY = worldPos.xz * tileScale;
    float2 uvZ = worldPos.xy * tileScale;

    float3 albX = LayerAlbedoArray.Sample(TerrainWrapSampler, float3(uvX, slice)).rgb;
    float3 albY = LayerAlbedoArray.Sample(TerrainWrapSampler, float3(uvY, slice)).rgb;
    float3 albZ = LayerAlbedoArray.Sample(TerrainWrapSampler, float3(uvZ, slice)).rgb;
    outAlbedo = albX * triW.x + albY * triW.y + albZ * triW.z;

    float3 ormX = LayerOrmArray.Sample(TerrainWrapSampler, float3(uvX, slice)).rgb;
    float3 ormY = LayerOrmArray.Sample(TerrainWrapSampler, float3(uvY, slice)).rgb;
    float3 ormZ = LayerOrmArray.Sample(TerrainWrapSampler, float3(uvZ, slice)).rgb;
    outOrm = ormX * triW.x + ormY * triW.y + ormZ * triW.z;

    // Whiteout world-space normal blending across YZ / XZ / XY planes
    float3 tnX = DecodeTerrainNormalXY(LayerNormalArray.Sample(TerrainWrapSampler, float3(uvX, slice)).xy);
    float3 tnY = DecodeTerrainNormalXY(LayerNormalArray.Sample(TerrainWrapSampler, float3(uvY, slice)).xy);
    float3 tnZ = DecodeTerrainNormalXY(LayerNormalArray.Sample(TerrainWrapSampler, float3(uvZ, slice)).xy);

    float3 nX = float3(tnX.z * sign(macroN.x) + macroN.x, tnX.x + macroN.y, tnX.y + macroN.z);
    float3 nY = float3(tnY.x + macroN.x, tnY.z * sign(macroN.y) + macroN.y, tnY.y + macroN.z);
    float3 nZ = float3(tnZ.x + macroN.x, tnZ.y + macroN.y, tnZ.z * sign(macroN.z) + macroN.z);
    outWorldNormal = NormalizeOrZero(nX * triW.x + nY * triW.y + nZ * triW.z);
}

void EvaluateTerrainLayer(float slice, float tileScale, float useTriplanar, float triFactor,
    float3 worldPos, float3 T, float3 B, float3 macroN,
    out float3 outAlbedo, out float3 outNormal, out float3 outOrm)
{
    float2 uv = worldPos.xy * tileScale;
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
    // Preserve all splat colors, height weights and planar ORM. Only the
    // base layer uses a detail normal, the others follow the heightfield.
    float3 coord = float3(uv, slice);
    outAlbedo = LayerAlbedoArray.Sample(TerrainWrapSampler, coord).rgb;
    outOrm = LayerOrmArray.Sample(TerrainWrapSampler, coord).rgb;
    outNormal = macroN;
    if (slice == 0.0)
    {
        float3 tn = DecodeTerrainNormalXY(LayerNormalArray.Sample(TerrainWrapSampler, coord).xy);
        outNormal = NormalizeOrZero(T * tn.x + B * tn.y + macroN * tn.z);
    }

    // The cliff layer reuses the top color and samples just the two sides.
    [branch]
    if (slice == 3.0 && useTriplanar > 0.5 && triFactor > 0.01)
    {
        float3 weights = macroN * macroN;
        weights *= weights;
        weights /= max(weights.x + weights.y + weights.z, 1e-5);
        float3 sideX = LayerAlbedoArray.Sample(TerrainWrapSampler, float3(worldPos.yz * tileScale, slice)).rgb;
        float3 sideY = LayerAlbedoArray.Sample(TerrainWrapSampler, float3(worldPos.xz * tileScale, slice)).rgb;
        outAlbedo = lerp(outAlbedo, sideX * weights.x + sideY * weights.y + outAlbedo * weights.z, triFactor);
    }
#else
    SampleLayerPlanar(slice, uv, T, B, macroN, outAlbedo, outNormal, outOrm);
    [branch]
    if (useTriplanar > 0.5 && triFactor > 0.01)
    {
        float3 triAlb, triN, triOrm;
        SampleLayerTriplanar(slice, worldPos, tileScale, macroN, triAlb, triN, triOrm);
        outAlbedo = lerp(outAlbedo, triAlb, triFactor);
        outNormal = NormalizeOrZero(lerp(outNormal, triN, triFactor));
        outOrm = lerp(outOrm, triOrm, triFactor);
    }
#endif
}

float4 Main(TerrainVertexOutput input) : SV_TARGET
{
    // 1. Reconstruct smooth pixel-level macro normal & tangent frame via 4-tap central differences
    float invRes = TerrainTexelParams.y;
    float hL = TerrainHeightmap.SampleLevel(TerrainClampSampler, input.terrainUv + float2(-invRes, 0.0), 0.0).r;
    float hR = TerrainHeightmap.SampleLevel(TerrainClampSampler, input.terrainUv + float2( invRes, 0.0), 0.0).r;
    float hD = TerrainHeightmap.SampleLevel(TerrainClampSampler, input.terrainUv + float2(0.0, -invRes), 0.0).r;
    float hU = TerrainHeightmap.SampleLevel(TerrainClampSampler, input.terrainUv + float2(0.0,  invRes), 0.0).r;

    float heightSpan = TerrainHeightParams.y;
    float dzdx = (hR - hL) * heightSpan / max(2.0 * TerrainTexelParams.z, 1e-4);
    float dzdy = (hU - hD) * heightSpan / max(2.0 * TerrainTexelParams.w, 1e-4);

    float3 macroN = NormalizeOrZero(float3(-dzdx, -dzdy, 1.0));
    float3 T = NormalizeOrZero(float3(1.0, 0.0, dzdx));
    float3 B = NormalizeOrZero(cross(macroN, T));

    // 2. Sample splat weights and compute Height-Based Splat Blending
    uint splatWidth, splatHeight;
    TerrainSplatMap.GetDimensions(splatWidth, splatHeight);
    float2 splatSize = float2(splatWidth, splatHeight);
    float2 site = saturate((input.worldPosition.xy - TerrainMinXY_SizeXY.xy) / TerrainMinXY_SizeXY.zw);
    float2 splatUv = (site * (splatSize - 1.0) + 0.5) / splatSize;
    float4 rawW = TerrainSplatMap.Sample(TerrainClampSampler, splatUv);
    float rawSum = rawW.x + rawW.y + rawW.z + rawW.w;
    rawW = rawSum > 1e-4 ? (rawW / rawSum) : float4(1.0, 0.0, 0.0, 0.0);

    float4 layerHeights = float4(0.5, 0.5, 0.5, 0.5);
    [branch] if (rawW.x > 0.005) layerHeights.x = LayerHeightArray.Sample(TerrainWrapSampler, float3(input.worldPosition.xy * LayerTileScales.x, 0.0)).r;
    [branch] if (rawW.y > 0.005) layerHeights.y = LayerHeightArray.Sample(TerrainWrapSampler, float3(input.worldPosition.xy * LayerTileScales.y, 1.0)).r;
    [branch] if (rawW.z > 0.005) layerHeights.z = LayerHeightArray.Sample(TerrainWrapSampler, float3(input.worldPosition.xy * LayerTileScales.z, 2.0)).r;
    [branch] if (rawW.w > 0.005) layerHeights.w = LayerHeightArray.Sample(TerrainWrapSampler, float3(input.worldPosition.xy * LayerTileScales.w, 3.0)).r;

    float heightStrength = max(MacroParams.w, 0.05);
    float4 scores = rawW + (layerHeights * heightStrength) * step(0.005, rawW);
    float maxScore = max(max(scores.x, scores.y), max(scores.z, scores.w));
    float contrast = clamp(dot(rawW, LayerHeightContrasts), 0.04, 0.65);
    float4 w = max(scores - (maxScore - contrast), 0.0) * step(0.005, rawW);
    float wSum = w.x + w.y + w.z + w.w;
    w = wSum > 1e-5 ? (w / wSum) : rawW;

    // 3. Evaluate active PBR layers with optional steep-slope triplanar projection
    float cosMin = TriplanarSlopeParams.x;
    float cosMax = TriplanarSlopeParams.y;
    float triFactor = 1.0 - smoothstep(cosMax, max(cosMin, cosMax + 0.001), macroN.z);

    float3 blendedAlbedo = float3(0.0, 0.0, 0.0);
    float3 blendedNormal = float3(0.0, 0.0, 0.0);
    float3 blendedOrm = float3(0.0, 0.0, 0.0);

    [branch]
    if (w.x > 0.005)
    {
        float3 a, n, o;
        EvaluateTerrainLayer(0.0, LayerTileScales.x, LayerTriplanarMask.x, triFactor, input.worldPosition, T, B, macroN, a, n, o);
        blendedAlbedo += a * w.x; blendedNormal += n * w.x; blendedOrm += o * w.x;
    }
    [branch]
    if (w.y > 0.005)
    {
        float3 a, n, o;
        EvaluateTerrainLayer(1.0, LayerTileScales.y, LayerTriplanarMask.y, triFactor, input.worldPosition, T, B, macroN, a, n, o);
        blendedAlbedo += a * w.y; blendedNormal += n * w.y; blendedOrm += o * w.y;
    }
    [branch]
    if (w.z > 0.005)
    {
        float3 a, n, o;
        EvaluateTerrainLayer(2.0, LayerTileScales.z, LayerTriplanarMask.z, triFactor, input.worldPosition, T, B, macroN, a, n, o);
        blendedAlbedo += a * w.z; blendedNormal += n * w.z; blendedOrm += o * w.z;
    }
    [branch]
    if (w.w > 0.005)
    {
        float3 a, n, o;
        EvaluateTerrainLayer(3.0, LayerTileScales.w, LayerTriplanarMask.w, triFactor, input.worldPosition, T, B, macroN, a, n, o);
        blendedAlbedo += a * w.w; blendedNormal += n * w.w; blendedOrm += o * w.w;
    }

    float3 normal = dot(blendedNormal, blendedNormal) > 1e-6 ? NormalizeOrZero(blendedNormal) : macroN;

    // 4. Dual-scale Macro Variation breaks far-distance tiling repetition
    float macroNear = MacroVariationMap.Sample(TerrainWrapSampler, input.worldPosition.xy * MacroParams.x).r;
    float macroFar = MacroVariationMap.Sample(TerrainWrapSampler, input.worldPosition.xy * MacroParams.y + float2(0.37, 0.71)).r;
    float macroVal = (macroNear * 0.55 + macroFar * 0.45) * 2.0 - 1.0; // [-1, 1]
    float3 baseColor = saturate(blendedAlbedo * (1.0 + macroVal * TriplanarSlopeParams.w));
    float materialAo = saturate(blendedOrm.r);
    float satRoughness = saturate(blendedOrm.g - macroVal * MacroParams.z);
    float satMetallic = saturate(blendedOrm.b);

    // 5. Shared Aurora PBR lighting, shadow, IBL, RTAO, RTShadow, fog & diagnostic visualizations
    float rtao = SampleScreenAo(input.position.xy);
    float combinedAo = materialAo * lerp(1.0, rtao, saturate(RtaoStrength));
    float3 lightDir = NormalizeOrZero(LightDirection);
    float rawShadow = RtShadowEnabled > 0.5
        ? SampleScreenShadow(input.position.xy)
        : DirectionalShadowVisibility(input.worldPosition, normal, lightDir);
    float shadowVisibility = TriplanarSlopeParams.z > 0.5 ? 1.0 : rawShadow;
    float3 viewDir = NormalizeOrZero(CameraPosition - input.worldPosition);
    // CDLOD interpolates the heightfield normal independently of the visible
    // triangle. At grazing angles small normal-map variations can flip N.V
    // across zero, dropping all direct light on isolated pixels. Keep the
    // shading normal in the visible hemisphere for both lighting paths.
    // The caster bias above still uses the original terrain normal.
    float facing = dot(normal, viewDir);
    if (facing < 0.001)
        normal = NormalizeOrZero(normal + (0.001 - facing) * viewDir);

    PbrLightingResult lighting;
    float3 f0 = lerp(0.04, baseColor, satMetallic);
    float nv = saturate(dot(normal, viewDir));
    float3 envFresnel = f0 + (max(1.0 - satRoughness, f0) - f0) * pow(1.0 - nv, 5.0);
    lighting.indirect = saturate(combinedAo) * ((1.0 - envFresnel) * (1.0 - satMetallic) *
        baseColor * SampleDiffuseEnvironment(normal) +
        envFresnel * SampleSpecularEnvironment(reflect(-viewDir, normal), satRoughness));
    float affecting;
    lighting.shadowVisibility = shadowVisibility;
    lighting.direct = EvaluateViewDirect(baseColor, satMetallic, satRoughness, normal, viewDir,
        input.worldPosition, CameraPosition, input.position.xy, lightDir, DirectionalRadiance(),
        lighting.shadowVisibility, affecting);
    float3 fogged = ApplyAtmosphereFog(lighting.indirect + lighting.direct, input.worldPosition, CameraPosition);
    // Use macroN for WalkableSlope mode so slope heatmap reflects true physical terrain slope.
    const int vizMode = (int)(RenderVizMode + 0.5);
    float3 vizNormal = (vizMode == 12) ? macroN : normal;
    float3 outputColor = SelectTerrainVisualizationColor(fogged, baseColor, vizNormal, satMetallic, satRoughness,
        materialAo, rtao, combinedAo, float3(0.0, 0.0, 0.0), lighting.direct, lighting.indirect,
        lighting.shadowVisibility, input.lodAndMorph.x);
    if ((int)(RenderVizMode + 0.5) == 15) outputColor = ClusterHeat(affecting);
    if (ShadowDebugMode > 0.5)
        outputColor = DirectionalShadowDebug(input.worldPosition, lighting.shadowVisibility);
    return float4(outputColor, 1.0);
}
