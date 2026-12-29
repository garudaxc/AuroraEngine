// Mobile only. Average an approximately 8x8 region, keeping coverage
// premultiplied. Normalized intervals also include the final odd row/column.
Texture2D<float4> Mirror : register(t0);
SamplerState LinearClamp : register(s0);
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Reduced : register(u0);

[numthreads(8, 8, 1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    Reduced.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) return;
    float4 sum = 0;
    [unroll] for (int y = 0; y < 4; ++y)
        [unroll] for (int x = 0; x < 4; ++x)
            sum += Mirror.SampleLevel(LinearClamp, (id.xy + (float2(x,y) + .5) * .25) / size, 0);
    Reduced[id.xy] = sum * (1.0 / 16);
}
