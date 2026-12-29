// Four clusters per group. The last row/column cover only actual viewport pixels.
cbuffer ComputeParams : register(b0)
{
    float4 Grid;          // columns, rows, slices, tile size
    float4 Projection;    // width, height, inverse X/Y projection scale
    float4 Depth;         // near, log2 scale, light count, words per cluster (-2 for compact)
    float4 Right;
    float4 Up;
    float4 Forward;       // xyz: camera axis, w: local light budget per cluster (0 unlimited)
};
Texture2D<float4> Lights : register(t0);
RWTexture2D<float> ClusterMasks : register(u0);
groupshared uint Votes[64];

#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
// Each of the four clusters owns up to 16 words of 16 lights.
groupshared uint Keys[4 * 256];
groupshared uint Cutoff[4];

bool OutsideSpot(float3 pos, float3 lo, float3 hi, float radius, float outerCos, float3 axis)
{
    float epsilon = max(0.001, 0.00001 * hi.z);
    // For half-angles <= 45 degrees, the sphere through apex and rim
    // encloses the entire sector and is smaller than the range sphere.
    if (outerCos >= 0.707107)
    {
        float r = radius / (2.0 * outerCos);
        float3 center = pos + axis * r;
        float3 gap = center - clamp(center, lo, hi);
        if (dot(gap, gap) > (r + epsilon) * (r + epsilon)) return true;
    }
    // Support plane tangent to the cone, facing the box centre.
    // Reject only when even the nearest box corner is outside the plane.
    float3 u = (lo + hi) * 0.5 - pos;
    float3 radial = u - axis * dot(u, axis);
    float r2 = dot(radial, radial);
    if (r2 <= 1e-9) return false;
    float3 plane = radial * rsqrt(r2) * outerCos - axis * sqrt(saturate(1.0 - outerCos * outerCos));
    return dot(plane, u) > dot(abs(plane), (hi - lo) * 0.5) + epsilon;
}

uint LightKey(uint index, float distanceSq, float4 spotRange, bool box, float peak)
{
    // Peak incident radiance at the nearest point of the box, before BRDF
    // and angular falloff. Match the smooth range attenuation in multi-light.
    float ratio = distanceSq / (spotRange.z * spotRange.z);
    float w = saturate(1.0 - ratio * ratio);
    // Box projectors emit parallel rays with constant intensity.
    float attenuation = box ? 1.0 : w * w / max(distanceSq, 1e-6);
    float score = peak * attenuation;
    // Descending priority (-100..100), positive float exponent + 8 mantissa
    // bits, then ascending CPU slot. Zero is reserved for an empty entry.
    uint priority = (uint)spotRange.w >> 16u;
    return (priority << 24) | ((asuint(max(0.0, score)) >> 15) << 8) | (255u - index);
}

// One linear pass over set bits per overflowing cluster. Each insertion into
// a descending four-key vector shifts at most four entries in parallel.
uint FindCutoff(uint row, uint words, uint limit)
{
    uint total = 0u;
    [loop] for (uint j = 0u; j < words; ++j) total += countbits(Votes[row * 16u + j]);
    if (total <= limit) return 0u;
    uint4 top = 0u, next = 0u;
    [loop] for (uint word = 0u; word < words; ++word)
    {
        uint candidates = Votes[row * 16u + word];
        [loop] while (candidates != 0u)
        {
            uint key = Keys[row * 256u + word * 16u + firstbitlow(candidates)];
            candidates &= candidates - 1u;
            if (limit > 4u)
            {
                uint carry = min(top.w, key);
                next = max(next, uint4(carry, min(next.xyz, carry)));
            }
            top = max(top, uint4(key, min(top.xyz, key)));
        }
    }
    return (limit > 4u ? next : top)[(limit - 1u) & 3u];
}

// Pack the same ascending slots as the two-level mask walk. Both output
// integers fit exactly in an R32F texel, including slot 0 and slot 255.
void WriteCompact(uint2 base, uint offset, uint words)
{
    uint count = 0u, indices = 0u;
    [loop] for (uint g = 0u; g < words; ++g)
    {
        uint bits = Votes[offset + g];
        [loop] while (bits != 0u)
        {
            uint index = g * 16u + firstbitlow(bits);
            bits &= bits - 1u;
            indices |= index << (count * 8u);
            ++count;
        }
    }
    ClusterMasks[base] = (float)((indices & 65535u) | (count << 16u));
    ClusterMasks[base + uint2(1u, 0u)] = (float)(indices >> 16u);
}
#endif

[numthreads(16, 4, 1)]
void Main(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID)
{
    uint x = group.x * 4u + lane.y;
    uint y = group.y;
    uint z = group.z;
    uint stride = (uint)abs(Depth.w);
    uint words = stride;
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
    bool compact = Depth.w < 0.0;
    if (compact) words = 1u + ((uint)Depth.z + 15u) / 16u;
#endif
    uint2 base = uint2(x * stride, y + z * (uint)Grid.y);
    uint member = 0u;
    uint limit = (uint)Forward.w;
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
    bool rank = limit > 0u && limit <= 8u && limit < (uint)Depth.z;
#endif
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
#ifdef GA_MOBILE_PRETRANSFORM
            float3 c = sphere.xyz;
#else
            float3 pos = sphere.xyz;
            float3 c = float3(dot(pos, Right.xyz), dot(pos, Up.xyz), dot(pos, Forward.xyz));
#endif
            float radius = sphere.w + max(0.0001, 0.00001 * limits.y);
            float3 delta = c - clamp(c, lo, hi);
            if (dot(delta, delta) <= radius * radius)
            {
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
                float4 shape = Lights.Load(int3(3, index, 0));
#ifdef GA_MOBILE_PRETRANSFORM
                // Point lights have zero axis. Box and atlas views never use this shader.
                float4 cone = Lights.Load(int3(6, index, 0));
                if (any(cone.xyz != 0.0) && OutsideSpot(c, lo, hi, radius, shape.y, cone.xyz)) continue;
                if (rank) Keys[lane.y * 256u + index] = LightKey(index, dot(delta, delta), shape, false, cone.w);
#else
                float type = Lights.Load(int3(0, index, 0)).w;
                if (type > 1.5 && type < 2.5)
                {
                    float3 d = normalize(Lights.Load(int3(1, index, 0)).xyz);
                    float3 axis = -float3(dot(d, Right.xyz), dot(d, Up.xyz), dot(d, Forward.xyz));
                    if (OutsideSpot(c, lo, hi, radius, shape.y, axis)) continue;
                }
                if (rank)
                {
                    float4 power = Lights.Load(int3(2, index, 0));
                    float peak = power.a * max(power.r, max(power.g, power.b));
                    Keys[lane.y * 256u + index] = LightKey(index, dot(delta, delta), shape, type > 2.5, peak);
                }
#endif
#endif
                member |= 1u << bit;
            }
        }
    }
    uint offset = lane.y * 16u;
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
    // Uniform branches: padded lanes also participate in every barrier.
    [branch] if (rank)
    {
        Votes[offset + lane.x] = member;
        GroupMemoryBarrierWithGroupSync();
        if (lane.x == 0u) Cutoff[lane.y] = FindCutoff(lane.y, words - 1u, limit);
        GroupMemoryBarrierWithGroupSync();
        uint threshold = Cutoff[lane.y];
        if (threshold != 0u)
        {
            uint candidates = member;
            [loop] while (candidates != 0u)
            {
                uint bit = firstbitlow(candidates);
                candidates &= candidates - 1u;
                if (Keys[lane.y * 256u + lane.x * 16u + bit] < threshold)
                    member &= ~(1u << bit);
            }
        }
    }
    else
#endif
    // Larger budgets and desktop keep the ranked view prefix.
    [branch] if (limit > 0u && limit < (uint)Depth.z)
    {
        Votes[offset + lane.x] = countbits(member);
        GroupMemoryBarrierWithGroupSync();
        uint prior = 0;
        [unroll] for (uint j = 0; j < 16u; ++j)
            if (j < lane.x) prior += Votes[offset + j];
        GroupMemoryBarrierWithGroupSync();
        if (prior >= limit) member = 0u;
        else
        {
            [loop] while (countbits(member) > limit - prior)
                member ^= 1u << firstbithigh(member);
        }
    }
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
    [branch] if (compact)
    {
        Votes[offset + lane.x] = member;
        GroupMemoryBarrierWithGroupSync();
        if (lane.x == 0u && valid) WriteCompact(base, offset, words - 1u);
        return;
    }
#endif
    if (valid) ClusterMasks[base + uint2(1u + lane.x, 0)] = (float)member;
    Votes[offset + lane.x] = member != 0u ? (1u << lane.x) : 0u;
    GroupMemoryBarrierWithGroupSync();
    if (lane.x == 0u && valid)
    {
        uint exists = 0;
        [unroll] for (uint i = 0; i < 16u; ++i) exists |= Votes[lane.y * 16u + i];
        ClusterMasks[base] = (float)exists;
    }
}
