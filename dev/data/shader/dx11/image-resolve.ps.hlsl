// Resolve the scene while still linear and before extracting bloom.
// Depth is the actual HDR color-pass D32, including external opaque/cutout draws.
cbuffer ViewParams_ImageResolve : register(b0)
{
    float4 SourceOutputSize; // source width/height, output width/height
    float4 DepthProjection;  // row-vector projection _33, _34, _43, _44
    float4 FocusRanges;      // near full/zero, far zero/full
    float BlurRadius;        // output pixels
};

Texture2D SceneColor : register(t0);
Texture2D<float> SceneDepth : register(t1);
SamplerState SceneSampler : register(s0);

float4 Scene(float2 pixel)
{
    return SceneColor.SampleLevel(SceneSampler, pixel / SourceOutputSize.xy, 0);
}

// Exact area weights for fractional 1x..2x supersampling. An output footprint
// can intersect three texels per axis. Combine the first two in one linear tap.
float4 Integrate(float2 pixel, float2 scale)
{
    float2 start = pixel - 0.5 * scale;
    float2 base = floor(start);
    float2 a = 1.0 - frac(start);
    float2 b = saturate(scale - a);
    float2 w = max(0.0, scale - a - b) / scale;
    float2 lo = base + 0.5 + b / (a + b);
    float2 hi = base + 2.5;
    float4 row0 = lerp(Scene(lo), Scene(float2(hi.x, lo.y)), w.x);
    float4 row1 = lerp(Scene(float2(lo.x, hi.y)), Scene(hi), w.x);
    return lerp(row0, row1, w.y);
}

float Depth(float2 pixel)
{
    int2 p = int2(clamp(pixel, 0.0, SourceOutputSize.xy - 1.0));
    return SceneDepth.Load(int3(p, 0));
}

float SignedBlur(float d)
{
    // Invert z_ndc = (z * P33 + P43) / (z * P34 + P44).
    // Works with the scene camera's perspective and orthographic projections.
    float z = abs(DepthProjection.z - d * DepthProjection.w) /
        max(1e-10, abs(d * DepthProjection.y - DepthProjection.x));
    float2 t = saturate((z - FocusRanges.xz) / max(1e-7, FocusRanges.yw - FocusRanges.xz));
    t = t * t * (3.0 - 2.0 * t);
    float nearBlur = FocusRanges.y > FocusRanges.x ? 1.0 - t.x : 0.0;
    float farBlur = FocusRanges.w > FocusRanges.z ? t.y : 0.0;
    return (farBlur - nearBlur) * BlurRadius;
}

float4 Main(float4 position : SV_POSITION) : SV_TARGET
{
    float2 scale = SourceOutputSize.xy / SourceOutputSize.zw;
    float2 p = position.xy * scale;
    float4 center;
    [branch]
    if (all(scale == 1.0) || all(scale == 2.0))
        center = Scene(p);
    else
        center = Integrate(p, scale);
    if (BlurRadius <= 0.0) return center;

    // Keep a fine foreground silhouette in focus even for partially covered pixels.
    float d = Depth(p);
    if (any(scale > 1.0))
    {
        float2 r = 0.5 * (scale - 1.0);
        d = min(d, min(min(Depth(p - r), Depth(p + r)),
                       min(Depth(p + float2(r.x, -r.y)), Depth(p + float2(-r.x, r.y)))));
    }
    float coc = SignedBlur(d);
    float radius = abs(coc);
    if (radius < 0.5) return center;

    // A fixed golden-angle disk, independent of shot history. Reject sharp
    // silhouettes and samples from the opposite side of the focal plane.
    float4 sum = center;
    float weight = 1.0;
    float2 dir = float2(1.0, 0.0);
    const int count = 40;
    [loop]
    for (int i = 0; i < count; ++i)
    {
        float distancePx = radius * sqrt((i + 0.5) / count);
        float2 coord = p + dir * (distancePx * scale);
        float other = SignedBlur(Depth(coord));
        float w = coc * other > 0.0 ? saturate(abs(other) + 0.5 - distancePx) : 0.0;
        sum += Scene(coord) * w;
        weight += w;
        dir = float2(-0.73736888 * dir.x - 0.67549029 * dir.y,
                      0.67549029 * dir.x - 0.73736888 * dir.y);
    }
    return lerp(center, sum / weight, saturate(radius - 0.5));
}
