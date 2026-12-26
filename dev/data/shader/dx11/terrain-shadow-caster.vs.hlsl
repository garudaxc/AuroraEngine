#include "terrain-common.hlsli"

cbuffer ViewParams : register(b0)
{
    float4x4 ShadowWorldToClip;
};

float4 Main(TerrainVertexInput input) : SV_POSITION
{
    float3 worldPos;
    float2 terrainUv;
    float morphFactor;
    EvaluateMorphedTerrainVertex(input, worldPos, terrainUv, morphFactor);
    return mul(float4(worldPos, 1.0), ShadowWorldToClip);
}
