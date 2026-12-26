cbuffer ComputeParams : register(b0)
{
    uint SrcWidth;
    uint SrcHeight;
    uint DstWidth;
    uint DstHeight;
};

Texture2D<float> SceneDepth : register(t0);
RWTexture2D<float> HiZMip0 : register(u0);

float LoadDepthClamped(uint2 coord, uint2 maxCoord)
{
    const uint2 c = min(coord, maxCoord);
    return SceneDepth.Load(int3(c.x, c.y, 0));
}

[numthreads(8, 8, 1)]
void Main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 dstCoord = dispatchThreadId.xy;
    if (dstCoord.x >= DstWidth || dstCoord.y >= DstHeight)
        return;

    const uint2 srcMax = uint2(SrcWidth > 0u ? SrcWidth - 1u : 0u, SrcHeight > 0u ? SrcHeight - 1u : 0u);
    const uint2 srcBase = dstCoord * 2u;

    float d00 = LoadDepthClamped(srcBase + uint2(0u, 0u), srcMax);
    float d10 = LoadDepthClamped(srcBase + uint2(1u, 0u), srcMax);
    float d01 = LoadDepthClamped(srcBase + uint2(0u, 1u), srcMax);
    float d11 = LoadDepthClamped(srcBase + uint2(1u, 1u), srcMax);
    float maxDepth = max(max(d00, d10), max(d01, d11));

    // Conservative 3x3 edge reduction for odd source dimensions (zero false-negative occlusion).
    const bool extraX = ((SrcWidth & 1u) != 0u) && (dstCoord.x == DstWidth - 1u) && (srcBase.x + 2u < SrcWidth);
    const bool extraY = ((SrcHeight & 1u) != 0u) && (dstCoord.y == DstHeight - 1u) && (srcBase.y + 2u < SrcHeight);
    if (extraX)
    {
        float d20 = LoadDepthClamped(srcBase + uint2(2u, 0u), srcMax);
        float d21 = LoadDepthClamped(srcBase + uint2(2u, 1u), srcMax);
        maxDepth = max(maxDepth, max(d20, d21));
    }
    if (extraY)
    {
        float d02 = LoadDepthClamped(srcBase + uint2(0u, 2u), srcMax);
        float d12 = LoadDepthClamped(srcBase + uint2(1u, 2u), srcMax);
        maxDepth = max(maxDepth, max(d02, d12));
    }
    if (extraX && extraY)
    {
        float d22 = LoadDepthClamped(srcBase + uint2(2u, 2u), srcMax);
        maxDepth = max(maxDepth, d22);
    }

    HiZMip0[dstCoord] = maxDepth;
}
