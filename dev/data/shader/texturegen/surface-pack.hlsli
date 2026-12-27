// Four source planes, or the preceding mip and optional base-alpha mip.
// MapKind matches TextureGen::Map. All fields are linear except encoded normals.
cbuffer ComputeParams : register(b0)
{
    uint2 Size;
    uint2 DispatchOffset;
    uint MapKind;
    uint Present;
    uint Flags;
    float Cutoff;
};
Texture2D<float4> X : register(t0);
Texture2D<float4> Y : register(t1);
Texture2D<float4> Z : register(t2);
Texture2D<float4> W : register(t3);
Texture2D<float4> BasePlane : register(t4);
SamplerState Filter : register(s0);

float3 Unit(float3 n)
{
    float len = dot(n,n);
    return len > 1e-6 ? n * rsqrt(len) : float3(0,0,1);
}
float4 Pack(float2 uv)
{
    float4 x = (Present & 1) ? X.SampleLevel(Filter,uv,0) : float4(1,1,1,1);
    if (Flags & 2) x = float4(x.rrr,1);
    float y = (Present & 2) ? Y.SampleLevel(Filter,uv,0).r : 1;
    if (MapKind == 0)
        return float4(saturate(x.rgb), saturate(x.a * y));
    if (MapKind == 1)
    {
        float3 n = (Flags & 4) ? x.rgb : x.rgb * 2.0 - 1.0;
        return float4(Unit(n) * 0.5 + 0.5,1);
    }
    if (MapKind == 2)
    {
        float z = (Present & 4) ? Z.SampleLevel(Filter,uv,0).r : 1;
        float w = (Present & 8) ? W.SampleLevel(Filter,uv,0).r : 0;
        if (Flags & 8)
        {
            float3 color = BasePlane.SampleLevel(Filter,uv,0).rgb;
            w = min(w,min(color.r,min(color.g,color.b)));
        }
        return saturate(float4(x.r,y,z,w));
    }
    return float4(max(0,x.rgb),1);
}

// Preserve a discrete cutout locally. Quantize the area above the true clip
// threshold with a 4x4 ordered pattern, changing alpha only when necessary.
float ClipCoverage(uint2 pos, float a, float coverage)
{
    if (Cutoff <= 0 || Cutoff > 1) return a;
    uint2 lo = pos & 1;
    uint2 hi = (pos >> 1) & 1;
    uint order = ((lo.x ^ lo.y) * 2 + lo.y) * 4 + (hi.x ^ hi.y) * 2 + hi.y;
    float threshold = ceil(Cutoff * 255.0) / 255.0;
    return (coverage * 16 > float(order) + 0.5) ? max(threshold,a) : min(threshold-1.0/255.0,a);
}
float4 Reduce(uint2 pos)
{
    uint2 source;
    X.GetDimensions(source.x,source.y);
    float2 scale = float2(source) / float2(Size);
    float2 low = pos * scale;
    float2 high = (pos+1) * scale;
    float4 sum = 0;
    float alpha = 0, coverage = 0, area = 0;
    // A half-resolution odd edge visits at most three samples in each axis.
    uint2 stop = min(source, uint2(ceil(high)));
    [loop] for (uint y = uint(low.y); y < stop.y; ++y)
    [loop] for (uint x = uint(low.x); x < stop.x; ++x)
    {
        uint2 pt = uint2(x,y);
        float2 span = min(high,float2(pt+1)) - max(low,float2(pt));
        float weight = span.x * span.y;
        float4 value = X.Load(int3(pt,0));
        area += weight;
        if (MapKind == 0)
        {
            value.rgb *= value.a;
            coverage += value.a >= Cutoff ? weight : 0;
        }
        if (MapKind == 2 && (Flags & 8))
        {
            float a = Y.Load(int3(pt,0)).a;
            value.a *= a;
            alpha += a * weight;
        }
        sum += value * weight;
    }
    if (MapKind == 0)
        return float4(sum.rgb/max(sum.a,1e-7), ClipCoverage(pos,sum.a/area,coverage/area));
    if (MapKind == 1)
        return float4(Unit(sum.xyz * 2.0 / area - 1.0) * 0.5 + 0.5,1);
    float4 result = sum / area;
    if (MapKind == 2 && (Flags & 8))
        result.a = sum.a / max(alpha,1e-7);
    return result;
}
[numthreads(8,8,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    uint2 pos = id.xy + DispatchOffset;
    if (any(pos >= Size)) return;
    if (Flags & 1)
        Result[pos] = Reduce(pos);
    else
        Result[pos] = Pack((float2(pos)+0.5)/float2(Size));
}
