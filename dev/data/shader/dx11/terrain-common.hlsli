#ifndef GA_TERRAIN_COMMON_HLSLI
#define GA_TERRAIN_COMMON_HLSLI

Texture2D<float> TerrainHeightmap : register(t0);
SamplerState TerrainClampSampler : register(s0);

cbuffer DrawParams : register(b1)
{
    float4 TerrainMinXY_SizeXY;   // xy = worldMinXY, zw = worldSizeXY
    float4 TerrainHeightParams;   // x = worldOriginZ + minHeight, y = maxHeight - minHeight, z = patchGridSize, w = maxLodLevel
    float4 TerrainTexelParams;    // x = heightRes, y = 1.0 / heightRes, z = cellSizeX, w = cellSizeY
    float4 TerrainMorphCamera;    // xyz = morph reference camera world position, w = enableMorph (0 or 1)
};

struct TerrainVertexInput
{
    float2 gridUv : TEXCOORD0;
    float4 instOriginSize : TEXCOORD1; // xy = patchMinXY, z = sizeX, w = lodLevel
    float4 instMorph : TEXCOORD2;      // x = morphStart, y = morphEnd, z = sizeY, w = unused
};

struct TerrainVertexOutput
{
    float4 position : SV_POSITION;
    float3 worldPosition : TEXCOORD0;
    float2 terrainUv : TEXCOORD1;
    float2 lodAndMorph : TEXCOORD2;
};

float2 WorldXYToTerrainUv(float2 worldXY)
{
    float2 norm = saturate((worldXY - TerrainMinXY_SizeXY.xy) / max(TerrainMinXY_SizeXY.zw, 1e-4));
    float res = max(TerrainTexelParams.x, 2.0);
    float invRes = TerrainTexelParams.y;
    return (norm * (res - 1.0) + 0.5) * invRes;
}

float SampleTerrainWorldZ(float2 worldXY)
{
    float2 uv = WorldXYToTerrainUv(worldXY);
    float normH = TerrainHeightmap.SampleLevel(TerrainClampSampler, uv, 0.0).r;
    return TerrainHeightParams.x + normH * TerrainHeightParams.y;
}

void EvaluateMorphedTerrainVertex(TerrainVertexInput input, out float3 outWorldPos, out float2 outTerrainUv, out float outMorphFactor)
{
    float gridSize = max(TerrainHeightParams.z, 2.0);
    float2 gridCoord = input.gridUv * gridSize;
    float2 patchSize = float2(input.instOriginSize.z, input.instMorph.z);
    float2 baseWorldXY = input.instOriginSize.xy + input.gridUv * patchSize;
    float baseZ = SampleTerrainWorldZ(baseWorldXY);

    float morphFactor = 0.0;
    if (TerrainMorphCamera.w > 0.5)
    {
        float distToCam = length(TerrainMorphCamera.xyz - float3(baseWorldXY, baseZ));
        morphFactor = saturate((distToCam - input.instMorph.x) / max(input.instMorph.y - input.instMorph.x, 1e-4));
    }

    // Even grid coordinates stay fixed; odd coordinates smoothly slide onto parent coarse vertices.
    float2 fracPart = frac(gridCoord * 0.5) * 2.0;
    float2 morphedGrid = gridCoord - fracPart * morphFactor;
    float2 finalWorldXY = input.instOriginSize.xy + (morphedGrid / gridSize) * patchSize;
    // Clamp strictly inside terrain footprint to avoid extrapolating past borders.
    finalWorldXY = clamp(finalWorldXY, TerrainMinXY_SizeXY.xy, TerrainMinXY_SizeXY.xy + TerrainMinXY_SizeXY.zw);

    float finalZ = SampleTerrainWorldZ(finalWorldXY);
    outWorldPos = float3(finalWorldXY, finalZ);
    outTerrainUv = WorldXYToTerrainUv(finalWorldXY);
    outMorphFactor = morphFactor;
}

#endif
