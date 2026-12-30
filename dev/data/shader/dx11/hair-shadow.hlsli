#ifndef GA_HAIR_SHADOW_HLSLI
#define GA_HAIR_SHADOW_HLSLI

// The four cumulative values are relative to the first strand at this texel.
// A clear texel has first depth 1e6 m and consequently all weights are zero.
float HairTransmissionAt(float gap, float4 values)
{
    float4 t = saturate((gap - float4(0, .003, .012, .040)) / float4(.003, .009, .028, .120));
    t.x = t.x * t.x * (3.0 - 2.0 * t.x);
    return saturate(1.0 + dot(t, values - float4(1.0, values.xyz)));
}

// Shared by strand shading and opaque receivers. clip.z is positive light
// depth in metres (the projection W). Strength is applied by the caller.
float HairVisibility(Texture2D<float> depth, Texture2D<float4> transmission,
                     float3 clip, float4 params, bool self)
{
    [branch] if (params.x <= 0 || params.y <= 0 || clip.z <= 0 || any(abs(clip.xy) >= clip.z))
        return 1.0;
    float size = rcp(params.y);
    float2 p = (clip.xy / clip.z * float2(.5, -.5) + .5) * size - .5;
    int2 base = int2(floor(p));
    float2 f = frac(p);
    float z = clip.z - (self ? .0005 : 0.0);
    float center = 0, wide = 0, gapSum = 0;
    // Evaluate T before filtering so an empty neighbour cannot shift the
    // depth origin of a strand. Self shading only needs the bilinear footprint.
    [unroll] for (int j = self ? 0 : -1; j <= (self ? 1 : 2); ++j)
    [unroll] for (int i = self ? 0 : -1; i <= (self ? 1 : 2); ++i)
    {
        int2 offset = int2(i, j);
        int2 tap = clamp(base + offset, 0, int(size + .5) - 1);
        float gap = max(0.0, z - depth.Load(int3(tap, 0)));
        float T = HairTransmissionAt(gap, transmission.Load(int3(tap, 0)));
        float2 d = abs(float2(offset) - f);
        float2 w = saturate(1.0 - d);
        center += T * w.x * w.y;
        if (!self)
        {
            // Bilinear 3x3 box filter. Only occluding taps estimate the
            // blocker distance, including at a silhouette next to empty texels.
            float2 tent = saturate(2.0 - d);
            float opacity = (1.0 - T) * tent.x * tent.y;
            wide += opacity;
            gapSum += gap * opacity;
        }
    }
    if (self) return center;
    // Approximate the penumbra in texels for the fitted spot projections.
    // Limit the blur to this footprint, keeping contact shadows sharp.
    float gap = gapSum / max(wide, 1e-4);
    float radius = size * params.z * gap / max(z * (z - gap), 1e-5);
    return lerp(center, 1.0 - wide / 9.0, saturate(radius * .65));
}

#endif
