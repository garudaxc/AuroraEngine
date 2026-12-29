#define BLOOM_COMPUTE
#include "bloom-prefilter.hlsli"

#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Prefiltered : register(u0);

// For a 2:1 downsample, adjacent outputs share their outer 3x3 samples
// and the four diagonal samples halfway between output pixel centers.
groupshared float4 centers[100];
groupshared float4 diagonals[81];

float4 WeightedTap(float2 pixel)
{
    float3 c = SampleTap(pixel, 0.0);
    float weight = ExposureClamp.z > 0.5 ? KarisWeight(c) : 1.0;
    return float4(c * weight, weight);
}

[numthreads(8, 8, 1)]
void Main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID,
          uint lane : SV_GroupIndex, uint3 dst : SV_DispatchThreadID)
{
    // The first output center is one source pixel from the viewport edge.
    float2 origin = ViewportPixels.xy + group.xy * 16;
    for (uint i = lane; i < 100; i += 64)
        centers[i] = WeightedTap(origin + 2.0 * float2(i % 10, i / 10) - 1.0);
    for (uint j = lane; j < 81; j += 64)
        diagonals[j] = WeightedTap(origin + 2.0 * float2(j % 9, j / 9));
    GroupMemoryBarrierWithGroupSync();
    if (any(dst.xy >= uint2(ViewportPixels.zw - ViewportPixels.xy) / 2))
        return;

    uint c = (local.y + 1) * 10 + local.x + 1;
    uint d = local.y * 9 + local.x;
    float4 value = centers[c] * 0.125
        + (centers[c-11] + centers[c-9] + centers[c+9] + centers[c+11]) * 0.03125
        + (centers[c-10] + centers[c-1] + centers[c+1] + centers[c+10]) * 0.0625
        + (diagonals[d] + diagonals[d+1] + diagonals[d+9] + diagonals[d+10]) * 0.125;
    Prefiltered[dst.xy] = float4(max(value.rgb / max(value.a, 1e-5), 0.0), 1.0);
}
