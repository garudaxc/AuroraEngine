cbuffer ComputeParams : register(b0)
{
    uint ArgCount;
    uint ClearStats;
    uint Pad0;
    uint Pad1;
};

RWByteAddressBuffer IndirectArgs : register(u0);
RWByteAddressBuffer CullStats : register(u1);

[numthreads(64, 1, 1)]
void Main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint idx = dispatchThreadId.x;
    if (idx < ArgCount)
    {
        // DrawIndexedIndirectArgs: {indexCount, instanceCount, startIndex, baseVertex, startInstance} (20 bytes)
        IndirectArgs.Store(idx * 20u + 4u, 0u);
    }
    if (ClearStats != 0u && idx < 16u)
    {
        // GpuCullStats: 16 uint32 counters (64 bytes)
        CullStats.Store(idx * 4u, 0u);
    }
}
