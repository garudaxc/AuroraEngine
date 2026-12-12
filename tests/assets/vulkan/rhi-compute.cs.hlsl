StructuredBuffer<uint> InputValues : register(t1);
RWByteAddressBuffer OutputValues : register(u2);

cbuffer ComputeParams : register(b3)
{
    uint Multiplier;
    uint Addend;
    uint ElementCount;
};

[numthreads(4, 1, 1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    if (id.x < ElementCount)
        OutputValues.Store(id.x * 4, InputValues[id.x] * Multiplier + Addend);
}
