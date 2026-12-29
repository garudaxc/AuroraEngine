Texture2D<float4> SourceColor : register(t0);
Texture2D<float> SourceDepth : register(t1);
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> OutColor : register(u0);
RWTexture2D<float> OutDepth : register(u1);

[numthreads(8, 8, 1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    uint2 p = id.xy;
    uint2 src, dst;
    SourceColor.GetDimensions(src.x, src.y);
    OutColor.GetDimensions(dst.x, dst.y);
    if (any(p >= dst)) return;
    if (all(src == dst))
    {
        OutColor[p] = SourceColor.Load(int3(p, 0));
        OutDepth[p] = SourceDepth.Load(int3(p, 0));
        return;
    }

    // Each target cell covers its exact normalized UV interval. Odd axes
    // overlap a third texel, which must participate in both neighboring depth
    // minima. Weight it by covered area for linear, premultiplied RGBA.
    // With floor-halved mip sizes, each footprint starts at 2*p and
    // covers two texels on an even axis, three on an odd axis, one at
    // size 1. Integer subpixels preserve tiny weights at large odd widths.
    uint2 first = 2 * p;
    uint2 end = first + min(src, 2u + (src & 1u));
    uint2 lo = p * src;
    uint2 hi = lo + src;
    float4 sum = 0;
    float nearest = 1;
    [loop] for (uint y = first.y; y < end.y; ++y)
    {
        [loop] for (uint x = first.x; x < end.x; ++x)
        {
            uint2 q = uint2(x, y) * dst;
            uint2 w = min(q + dst, hi) - max(q, lo);
            sum += SourceColor.Load(int3(x, y, 0)) * (w.x * w.y);
            nearest = min(nearest, SourceDepth.Load(int3(x, y, 0)));
        }
    }
    OutColor[p] = sum / float(src.x * src.y);
    OutDepth[p] = nearest;
}
