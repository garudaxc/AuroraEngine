#include "view.hlsli"
#include "terrain-common.hlsli"

TerrainVertexOutput Main(TerrainVertexInput input)
{
    float3 worldPos;
    float2 terrainUv;
    float morphFactor;
    EvaluateMorphedTerrainVertex(input, worldPos, terrainUv, morphFactor);

    TerrainVertexOutput output;
    output.position = mul(float4(worldPos, 1.0), ViewProjection);
    output.worldPosition = worldPos;
    output.terrainUv = terrainUv;
    output.lodAndMorph = float2(input.instOriginSize.w, morphFactor);
    return output;
}
