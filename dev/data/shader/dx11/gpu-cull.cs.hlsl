// GPU Driven Cluster + Instance Frustum, Distance, LOD & Conservative Hi-Z Culling
// Workgroup size: 64 threads = 1 spatially coherent Morton cluster.

static const uint CULL_FLAG_HIZ_ENABLED     = 1u << 0;
static const uint CULL_FLAG_OCCLUDERS_ONLY  = 1u << 1;
static const uint CULL_FLAG_SHADOW_PASS     = 1u << 2;
static const uint CULL_FLAG_SKIP_DISTANCE   = 1u << 3;

static const uint CLUSTER_FLAG_CAST_SHADOW  = 1u << 0;
static const uint CLUSTER_FLAG_IS_OCCLUDER  = 1u << 1;
static const uint CLUSTER_FLAG_SKIP_HIZ     = 1u << 2;

struct GpuSceneInstance
{
    float4 row0;
    float4 row1;
    float4 row2;
    float4 color;
    float4 worldSphere; // xyz = worldCenter, w = worldRadius
};

struct GpuInstanceCluster
{
    float4 boundSphere; // xyz = clusterCenter, w = clusterRadius
    uint firstInstance;
    uint instanceCount;
    uint batchIndex;
    uint flags;
};

struct GpuDrawBatchDesc
{
    uint4 lodAndFlags;          // x = lodCount (1..4), y = asuint(forcedLod), z = minLod, w = pad
    float4 cullParams;          // x = lodBias, y = cullDistanceSq, z = minScreenSize, w = pad
    float4 lodThresholds;       // screen-height ratio thresholds for LOD0..LOD3
    uint4 lodArgIndices;        // base IndirectArgs index per LOD
    uint4 lodSubMeshCounts;     // consecutive SubMesh IndirectArgs count per LOD
    uint4 lodVisibleOffsets;    // base instance index inside VisibleInstances per LOD
    uint4 lodVisibleCapacities; // max writable instances per LOD
};

cbuffer ComputeParams : register(b0)
{
    float4x4 ViewProj;
    float4 FrustumPlane0;
    float4 FrustumPlane1;
    float4 FrustumPlane2;
    float4 FrustumPlane3;
    float4 FrustumPlane4;
    float4 FrustumPlane5;
    float4 CameraPosAndTanHalfFov; // xyz = cameraPos, w = tan(fovY * 0.5)
    float4 HiZInfo;                // x = hiZWidth, y = hiZHeight, z = maxHiZMip, w = depthBias
    float4 ClipAndBias;            // x = nearPlane, y = globalLodBias, z = depthWidth, w = depthHeight
    float4 CountsAndFlagsBits;     // raw uint32 bits via asuint(): x=clusterCount, y=flags, z=writeStats, w=forceMinLod
};

StructuredBuffer<GpuSceneInstance> SceneInstances : register(t0);
StructuredBuffer<GpuInstanceCluster> Clusters : register(t1);
StructuredBuffer<GpuDrawBatchDesc> Batches : register(t2);
Texture2D<float> HiZPyramid : register(t3);

RWByteAddressBuffer IndirectArgs : register(u0);
RWByteAddressBuffer VisibleInstances : register(u1);
RWByteAddressBuffer CullStats : register(u2);

groupshared uint sClusterState;
groupshared uint sLodCount[4];
groupshared uint sLodGlobalBase[4];

bool SphereInsideFrustum(float3 center, float radius)
{
    if (dot(FrustumPlane0.xyz, center) + FrustumPlane0.w < -radius) return false;
    if (dot(FrustumPlane1.xyz, center) + FrustumPlane1.w < -radius) return false;
    if (dot(FrustumPlane2.xyz, center) + FrustumPlane2.w < -radius) return false;
    if (dot(FrustumPlane3.xyz, center) + FrustumPlane3.w < -radius) return false;
    if (dot(FrustumPlane4.xyz, center) + FrustumPlane4.w < -radius) return false;
    if (dot(FrustumPlane5.xyz, center) + FrustumPlane5.w < -radius) return false;
    return true;
}

bool IsOccludedByHiZ(float3 center, float radius)
{
    const float nearPlane = max(ClipAndBias.x, 1e-4);
    const float hiZWidth = HiZInfo.x;
    const float hiZHeight = HiZInfo.y;
    if (hiZWidth < 1.0 || hiZHeight < 1.0)
        return false;

    const float3 bMin = center - radius.xxx;
    const float3 bMax = center + radius.xxx;

    float minU = 1.0;
    float maxU = 0.0;
    float minV = 1.0;
    float maxV = 0.0;
    float minZ = 1.0;

    [unroll]
    for (uint c = 0u; c < 8u; ++c)
    {
        float3 corner = float3(
            (c & 1u) != 0u ? bMax.x : bMin.x,
            (c & 2u) != 0u ? bMax.y : bMin.y,
            (c & 4u) != 0u ? bMax.z : bMin.z);
        float4 clip = mul(float4(corner, 1.0), ViewProj);
        // Near-plane safety guard: any corner near or behind the camera forces conservative visibility.
        if (clip.w <= nearPlane)
            return false;
        float invW = 1.0 / clip.w;
        float ndcX = clip.x * invW;
        float ndcY = clip.y * invW;
        float ndcZ = clip.z * invW;
        float u = saturate(ndcX * 0.5 + 0.5);
        float v = saturate(0.5 - ndcY * 0.5);
        minU = min(minU, u);
        maxU = max(maxU, u);
        minV = min(minV, v);
        maxV = max(maxV, v);
        minZ = min(minZ, ndcZ);
    }

    if (minZ <= 0.0)
        return false;

    const uint maxMip = (uint)HiZInfo.z;
    const uint baseW = (uint)hiZWidth;
    const uint baseH = (uint)hiZHeight;
    const uint depthW = (ClipAndBias.z >= 1.0) ? (uint)ClipAndBias.z : (baseW * 2u);
    const uint depthH = (ClipAndBias.w >= 1.0) ? (uint)ClipAndBias.w : (baseH * 2u);

    // Exact texel mapping matching hiz-copy + hiz-downsample odd-edge absorption:
    // SceneDepth pixel p maps to HiZ mip 0 texel min(p >> 1, baseDim - 1),
    // and HiZ mip 0 texel p0 maps to mip m texel min(p0 >> m, mipDim - 1).
    const uint px0 = min((uint)floor(minU * (float)depthW), depthW - 1u);
    const uint px1 = min((uint)floor(maxU * (float)depthW), depthW - 1u);
    const uint py0 = min((uint)floor(minV * (float)depthH), depthH - 1u);
    const uint py1 = min((uint)floor(maxV * (float)depthH), depthH - 1u);

    const uint p0x0 = min(px0 >> 1u, baseW - 1u);
    const uint p0x1 = min(px1 >> 1u, baseW - 1u);
    const uint p0y0 = min(py0 >> 1u, baseH - 1u);
    const uint p0y1 = min(py1 >> 1u, baseH - 1u);

    const uint span = max(p0x1 - p0x0 + 1u, p0y1 - p0y0 + 1u);
    uint mip = (span <= 1u) ? 0u : min((uint)ceil(log2((float)span)), maxMip);

    uint mipW = max(1u, baseW >> mip);
    uint mipH = max(1u, baseH >> mip);
    uint x0 = min(p0x0 >> mip, mipW - 1u);
    uint x1 = min(p0x1 >> mip, mipW - 1u);
    uint y0 = min(p0y0 >> mip, mipH - 1u);
    uint y1 = min(p0y1 >> mip, mipH - 1u);

    // Guarantee span <= 1 texel in both axes so 4 corner taps strictly cover the projected box.
    if (((x1 - x0) > 1u || (y1 - y0) > 1u) && mip < maxMip)
    {
        mip += 1u;
        mipW = max(1u, baseW >> mip);
        mipH = max(1u, baseH >> mip);
        x0 = min(p0x0 >> mip, mipW - 1u);
        x1 = min(p0x1 >> mip, mipW - 1u);
        y0 = min(p0y0 >> mip, mipH - 1u);
        y1 = min(p0y1 >> mip, mipH - 1u);
    }

    float z00 = HiZPyramid.Load(int3(x0, y0, mip));
    float z10 = HiZPyramid.Load(int3(x1, y0, mip));
    float z01 = HiZPyramid.Load(int3(x0, y1, mip));
    float z11 = HiZPyramid.Load(int3(x1, y1, mip));
    float occluderMaxZ = max(max(z00, z10), max(z01, z11));
    return minZ > (occluderMaxZ + HiZInfo.w);
}

uint SelectLodLevel(float screenSize, int forcedLod, uint lodCount, uint minLod, float4 thresholds)
{
    if (forcedLod >= 0)
        return min((uint)forcedLod, lodCount - 1u);
    uint selected = 0u;
    float t[4] = { thresholds.x, thresholds.y, thresholds.z, thresholds.w };
    [unroll]
    for (uint i = 1u; i < 4u; ++i)
    {
        if (i < lodCount && screenSize <= t[i])
            selected = i;
    }
    return clamp(max(selected, minLod), 0u, lodCount - 1u);
}

void StoreGpuInstanceData64(uint byteOffset, GpuSceneInstance inst)
{
    VisibleInstances.Store4(byteOffset + 0u, asuint(inst.row0));
    VisibleInstances.Store4(byteOffset + 16u, asuint(inst.row1));
    VisibleInstances.Store4(byteOffset + 32u, asuint(inst.row2));
    VisibleInstances.Store4(byteOffset + 48u, asuint(inst.color));
}

[numthreads(64, 1, 1)]
void Main(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    const uint4 countsAndFlags = asuint(CountsAndFlagsBits);
    const uint clusterIdx = groupId.x;
    const uint lane = groupThreadId.x;
    if (clusterIdx >= countsAndFlags.x)
        return;

    const GpuInstanceCluster cluster = Clusters[clusterIdx];
    const GpuDrawBatchDesc batch = Batches[cluster.batchIndex];
    const uint flags = countsAndFlags.y;
    const bool writeStats = countsAndFlags.z != 0u;
    const bool hiZActive = ((flags & CULL_FLAG_HIZ_ENABLED) != 0u) && ((cluster.flags & CLUSTER_FLAG_SKIP_HIZ) == 0u);
    const bool skipDistance = (flags & (CULL_FLAG_SKIP_DISTANCE | CULL_FLAG_SHADOW_PASS)) != 0u;
    const float3 camPos = CameraPosAndTanHalfFov.xyz;

    // Step 1: Workgroup-level Cluster Early-Out (Thread 0)
    if (lane == 0u)
    {
        uint state = 1u;
        if ((flags & CULL_FLAG_OCCLUDERS_ONLY) != 0u && (cluster.flags & CLUSTER_FLAG_IS_OCCLUDER) == 0u)
        {
            state = 0u;
        }
        else if ((flags & CULL_FLAG_SHADOW_PASS) != 0u && (cluster.flags & CLUSTER_FLAG_CAST_SHADOW) == 0u)
        {
            state = 0u;
        }
        else
        {
            if (writeStats)
            {
                CullStats.InterlockedAdd(0u, 1u);                     // totalClusters
                CullStats.InterlockedAdd(16u, cluster.instanceCount); // totalInstances
            }
            const float3 cCenter = cluster.boundSphere.xyz;
            const float cRadius = max(cluster.boundSphere.w, 0.001);

            if (!SphereInsideFrustum(cCenter, cRadius))
            {
                state = 0u;
                if (writeStats)
                {
                    CullStats.InterlockedAdd(4u, 1u);                     // clustersCulledFrustum
                    CullStats.InterlockedAdd(20u, cluster.instanceCount); // instancesCulledFrustum
                }
            }
            else if (!skipDistance && batch.cullParams.y > 0.0)
            {
                float dist = max(0.0, length(cCenter - camPos) - cRadius);
                if (dist * dist > batch.cullParams.y)
                {
                    state = 0u;
                    if (writeStats)
                    {
                        CullStats.InterlockedAdd(8u, 1u);                     // clustersCulledDistance
                        CullStats.InterlockedAdd(24u, cluster.instanceCount); // instancesCulledDistance
                    }
                }
            }

            if (state != 0u && hiZActive && IsOccludedByHiZ(cCenter, cRadius))
            {
                state = 0u;
                if (writeStats)
                {
                    CullStats.InterlockedAdd(12u, 1u);                    // clustersCulledHiZ
                    CullStats.InterlockedAdd(28u, cluster.instanceCount); // instancesCulledHiZ
                }
            }
        }
        sClusterState = state;
    }

    if (lane < 4u)
    {
        sLodCount[lane] = 0u;
        sLodGlobalBase[lane] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    if (sClusterState == 0u)
        return;

    // Step 2: Per-instance fine frustum / distance / LOD / Hi-Z culling
    bool alive = false;
    uint selectedLod = 0u;
    GpuSceneInstance inst;

    if (lane < cluster.instanceCount)
    {
        inst = SceneInstances[cluster.firstInstance + lane];
        const float3 iCenter = inst.worldSphere.xyz;
        const float iRadius = max(inst.worldSphere.w, 0.001);

        if (!SphereInsideFrustum(iCenter, iRadius))
        {
            if (writeStats)
                CullStats.InterlockedAdd(20u, 1u); // instancesCulledFrustum
        }
        else
        {
            const float dist = length(iCenter - camPos);
            const float effDist = max(0.0, dist - iRadius);
            const float tanHalfFov = max(CameraPosAndTanHalfFov.w, 1e-4);
            const float lodBias = max(batch.cullParams.x * ClipAndBias.y, 0.01);
            const float rawScreenSize = (dist > iRadius * 1.05) ? (iRadius / (max(dist, 1e-4) * tanHalfFov)) : 1.0;
            const float screenSize = rawScreenSize * lodBias;

            bool distCulled = false;
            if (!skipDistance)
            {
                if (batch.cullParams.y > 0.0 && (effDist * effDist) > batch.cullParams.y)
                    distCulled = true;
                else if (batch.cullParams.z > 0.0 && screenSize < batch.cullParams.z)
                    distCulled = true;
            }

            if (distCulled)
            {
                if (writeStats)
                    CullStats.InterlockedAdd(24u, 1u); // instancesCulledDistance
            }
            else if (hiZActive && IsOccludedByHiZ(iCenter, iRadius))
            {
                if (writeStats)
                    CullStats.InterlockedAdd(28u, 1u); // instancesCulledHiZ
            }
            else
            {
                const uint lodCount = clamp(batch.lodAndFlags.x, 1u, 4u);
                const int forcedLod = asint(batch.lodAndFlags.y);
                const uint minLod = max(batch.lodAndFlags.z, countsAndFlags.w);
                selectedLod = SelectLodLevel(screenSize, forcedLod, lodCount, minLod, batch.lodThresholds);
                // An omitted decoration has no indirect argument. Its offset can belong to the next batch.
                alive = batch.lodSubMeshCounts[selectedLod] != 0u;
            }
        }
    }

    // Step 3: LDS aggregation (at most 1 global atomic per LOD per 64-instance cluster)
    uint localSlot = 0u;
    if (alive)
        InterlockedAdd(sLodCount[selectedLod], 1u, localSlot);
    GroupMemoryBarrierWithGroupSync();

    const uint lodCount = clamp(batch.lodAndFlags.x, 1u, 4u);
    uint argIndices[4] = { batch.lodArgIndices.x, batch.lodArgIndices.y, batch.lodArgIndices.z, batch.lodArgIndices.w };
    uint subCounts[4]  = { batch.lodSubMeshCounts.x, batch.lodSubMeshCounts.y, batch.lodSubMeshCounts.z, batch.lodSubMeshCounts.w };
    uint visOffsets[4] = { batch.lodVisibleOffsets.x, batch.lodVisibleOffsets.y, batch.lodVisibleOffsets.z, batch.lodVisibleOffsets.w };
    uint visCaps[4]    = { batch.lodVisibleCapacities.x, batch.lodVisibleCapacities.y, batch.lodVisibleCapacities.z, batch.lodVisibleCapacities.w };

    if (lane < lodCount)
    {
        const uint count = sLodCount[lane];
        if (count > 0u)
        {
            const uint baseArg = argIndices[lane];
            const uint cap = visCaps[lane];
            uint prev = 0u;
            IndirectArgs.InterlockedAdd(baseArg * 20u + 4u, count, prev);
            sLodGlobalBase[lane] = prev;

            const uint accepted = (prev < cap) ? min(count, cap - prev) : 0u;
            const uint dropped = count - accepted;
            if (dropped > 0u)
            {
                IndirectArgs.InterlockedMin(baseArg * 20u + 4u, cap);
                if (writeStats)
                    CullStats.InterlockedAdd(52u, dropped); // overflowDropped
            }

            const uint subCount = subCounts[lane];
            for (uint s = 1u; s < subCount; ++s)
            {
                if (accepted > 0u)
                {
                    IndirectArgs.InterlockedAdd((baseArg + s) * 20u + 4u, accepted);
                    if (dropped > 0u)
                        IndirectArgs.InterlockedMin((baseArg + s) * 20u + 4u, cap);
                }
            }

            if (writeStats && accepted > 0u)
            {
                CullStats.InterlockedAdd(32u, accepted);              // visibleTotal
                CullStats.InterlockedAdd(36u + lane * 4u, accepted);  // visibleByLod[lane]
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // Step 4: Compact surviving 64-byte GpuInstanceData into VisibleInstances
    if (alive)
    {
        const uint dstIndex = sLodGlobalBase[selectedLod] + localSlot;
        const uint cap = visCaps[selectedLod];
        if (dstIndex < cap)
        {
            const uint byteOffset = (visOffsets[selectedLod] + dstIndex) * 64u;
            StoreGpuInstanceData64(byteOffset, inst);
        }
    }
}
