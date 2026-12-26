#include "terrain-common.hlsli"

float4 Main(TerrainVertexOutput input) : SV_TARGET
{
    float invRes = TerrainTexelParams.y;
    float hL = TerrainHeightmap.SampleLevel(TerrainClampSampler, input.terrainUv + float2(-invRes, 0.0), 0.0).r;
    float hR = TerrainHeightmap.SampleLevel(TerrainClampSampler, input.terrainUv + float2( invRes, 0.0), 0.0).r;
    float hD = TerrainHeightmap.SampleLevel(TerrainClampSampler, input.terrainUv + float2(0.0, -invRes), 0.0).r;
    float hU = TerrainHeightmap.SampleLevel(TerrainClampSampler, input.terrainUv + float2(0.0,  invRes), 0.0).r;

    float heightSpan = TerrainHeightParams.y;
    float dzdx = (hR - hL) * heightSpan / max(2.0 * TerrainTexelParams.z, 1e-4);
    float dzdy = (hU - hD) * heightSpan / max(2.0 * TerrainTexelParams.w, 1e-4);
    float3 n = normalize(float3(-dzdx, -dzdy, 1.0));
    return float4(n, 1.0);
}
