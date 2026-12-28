// Four clusters per group. The last row/column cover only actual viewport pixels.
cbuffer ComputeParams : register(b0)
{
    float4 Grid;          // columns, rows, slices, tile size
    float4 Projection;    // width, height, inverse X/Y projection scale
    float4 Depth;         // near, log2 scale, light count, words per cluster
    float4 Right;
    float4 Up;
    float4 Forward;
};
Texture2D<float4> Lights : register(t0);
RWTexture2D<float> ClusterMasks : register(u0);
groupshared uint Votes[64];

[numthreads(16, 4, 1)]
void Main(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID)
{
    uint x = group.x * 4u + lane.y;
    uint y = group.y;
    uint z = group.z;
    uint words = (uint)Depth.w;
    uint2 base = uint2(x * words, y + z * (uint)Grid.y);
    uint member = 0u;
    bool valid = x < (uint)Grid.x && lane.x < words - 1u;
    if (valid)
    {
        // Inverse of the symmetric perspective projection, converted to positive view depth.
        float2 p0 = float2(x, y) * Grid.w;
        float2 p1 = min(p0 + Grid.ww, Projection.xy);
        float2 slope0 = (float2(p0.x, p1.y) / Projection.xy * float2(2, -2) + float2(-1, 1)) * Projection.zw;
        float2 slope1 = (float2(p1.x, p0.y) / Projection.xy * float2(2, -2) + float2(-1, 1)) * Projection.zw;
        float2 limits = Depth.xx * exp2(float2(z, z + 1u) / Depth.y);
        float3 lo = float3(min(slope0 * limits.x, slope0 * limits.y), limits.x);
        float3 hi = float3(max(slope1 * limits.x, slope1 * limits.y), limits.y);
        [loop]
        for (uint bit = 0; bit < 16u; ++bit)
        {
            uint index = lane.x * 16u + bit;
            if (index >= (uint)Depth.z) break;
            float4 sphere = Lights.Load(int3(5, index, 0));
            float3 pos = sphere.xyz;
            float3 c = float3(dot(pos, Right.xyz), dot(pos, Up.xyz), dot(pos, Forward.xyz));
            float radius = sphere.w + max(0.0001, 0.00001 * limits.y);
            float3 delta = c - clamp(c, lo, hi);
            if (dot(delta, delta) <= radius * radius)
                member |= 1u << bit;
        }
        ClusterMasks[base + uint2(1u + lane.x, 0)] = (float)member;
    }
    Votes[lane.y * 16u + lane.x] = member != 0u ? (1u << lane.x) : 0u;
    GroupMemoryBarrierWithGroupSync();
    if (lane.x == 0u && valid)
    {
        uint exists = 0;
        [unroll] for (uint i = 0; i < 16u; ++i) exists |= Votes[lane.y * 16u + i];
        ClusterMasks[base] = (float)exists;
    }
}
