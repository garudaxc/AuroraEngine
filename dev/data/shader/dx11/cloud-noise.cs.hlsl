// One-cell wrapped gutters allow filtering each slice with a normal 2D sampler.
cbuffer ComputeParams : register(b0)
{
    uint Seed;
    uint3 Padding;
};
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Noise : register(u0);

float Random(uint3 p)
{
    uint v = (p.x * 2246822519u) ^ (p.y * 3266489917u) ^ (p.z * 668265263u) ^ Seed;
    v ^= v >> 16;
    v *= 0x7feb352du;
    v ^= v >> 15;
    v *= 0x846ca68bu;
    v ^= v >> 16;
    return (v >> 8) * (1.0 / 16777216.0);
}

[numthreads(8,8,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    uint2 tile = id.xy / 66u;
    uint3 p = uint3((id.xy + 65u) % 66u, tile.x + tile.y * 8u) & 63u;
    // R: volume lattice, G: independent coverage lattice, constant across slices.
    Noise[id.xy] = float4(Random(p), Random(uint3(p.xy, 97u)), 0, 1);
}
