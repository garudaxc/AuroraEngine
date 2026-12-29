cbuffer ViewParams_DirectionalShadow : register(b3)
{
    float4x4 ShadowWorldToClip;
    float ShadowEnabled;
    float ShadowTexelWorldSize;
    float ShadowNormalBias;
    float ShadowDepthBias;
    // The original matrix is level zero and remains the single-map ABI.
    float4x4 ShadowWorldToClip1;
    float4x4 ShadowWorldToClip2;
    float4x4 ShadowWorldToClip3;
    float4 ShadowViewDepth;
    float4 ShadowSplits;
    float4 ShadowBlendStarts;
    float4 ShadowTexelSizes;
    float4 ShadowReceiverBias;
    float ShadowCascadeCount;
    float ShadowDebugMode;
    float ShadowPcfSamples;
};

Texture2D<float> DirectionalShadowMap : register(t4);

int DirectionalShadowLevel(float depth)
{
    if (depth <= ShadowSplits.x) return 0;
    if (depth <= ShadowSplits.y) return 1;
    if (ShadowCascadeCount < 3.0) return 2;
    return depth <= ShadowSplits.z ? 2 : (depth <= ShadowSplits.w ? 3 : 4);
}

float3 DirectionalShadowDebug(float3 worldPosition, float visibility)
{
    float z = dot(float4(worldPosition, 1), ShadowViewDepth);
    int level = DirectionalShadowLevel(z);
    if (ShadowDebugMode > 2.5) return visibility.xxx;
    if (level > 3 || level >= int(ShadowCascadeCount)) return float3(0.04,0.04,0.04);
    float fade = smoothstep(ShadowBlendStarts[level], ShadowSplits[level], z);
    if (ShadowDebugMode > 1.5) return float3(fade, 0.05, 1.0-fade);
    float3 tint = level == 0 ? float3(0.92,0.19,0.12) : level == 1 ? float3(0.21,0.83,0.36) :
                  level == 2 ? float3(0.1,0.43,1.0) : float3(1.0,0.72,0.1);
    return tint * (0.4 + 0.6*visibility);
}

float SampleDirectionalShadowLevel(float3 worldPosition, float3 worldNormal, float3 lightDir, int level)
{
    bool atlas = ShadowCascadeCount > 0.5;
    float texelSize = atlas ? ShadowTexelSizes[level] : ShadowTexelWorldSize;
    float sinTheta = 0.0;
    float3 biasedPos = worldPosition;
    if (dot(worldNormal, worldNormal) > 0.25)
    {
        float3 n = worldNormal * rsqrt(max(dot(worldNormal, worldNormal), 1e-12));
        float3 l = lightDir * rsqrt(max(dot(lightDir, lightDir), 1e-12));
        float ndotl = saturate(dot(n, l));
        sinTheta = sqrt(saturate(1.0 - ndotl * ndotl));
        if (texelSize > 0.0)
            biasedPos += n * (ShadowNormalBias * texelSize * (0.35 + 0.65 * sinTheta));
    }

    float4 pos = float4(biasedPos, 1.0);
    float4 clip = level == 0 ? mul(pos, ShadowWorldToClip) :
        level == 1 ? mul(pos, ShadowWorldToClip1) :
        level == 2 ? mul(pos, ShadowWorldToClip2) : mul(pos, ShadowWorldToClip3);
    float3 projected = clip.xyz / clip.w;
    float2 uv = projected.xy * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv >= 1.0) || projected.z < 0.0 || projected.z > 1.0)
        return 1.0;

    uint width, height;
    DirectionalShadowMap.GetDimensions(width, height);
    int2 size = int2(width, height);
    if (atlas) size = int2(width >> 1, height >> 1);
    int2 origin = int2(level & 1, level >> 1) * size;
    float baseBias = ShadowDepthBias > 0.0 ? ShadowDepthBias : 0.00025;
    if (atlas) baseBias = ShadowReceiverBias[level];
    float receiverDepth = projected.z - baseBias * (1.0 + 1.5 * sinTheta);

    float2 texelCoord = uv * float2(size);
#ifdef GA_MOBILE_COMPACT
    // The compact permutation is selected only for the mobile four-tap
    // kernel. Other settings, including automatic selection, use the full PS.
    const float taps = 4.0;
#else
    const float taps = ShadowPcfSamples;
#endif
    [branch] if (taps == 1.0)
        return receiverDepth <= DirectionalShadowMap.Load(int3(origin + min(int2(texelCoord), size-1),0)) ? 1.0 : 0.0;
    [branch] if (taps == 4.0)
    {
        float2 p = texelCoord - 0.5;
        int2 first = int2(floor(p));
        float2 weight = frac(p);
        float sum = 0;
        [unroll] for (int j = 0; j < 2; ++j)
        [unroll] for (int i = 0; i < 2; ++i)
        {
            int2 pixel = origin + clamp(first + int2(i,j), int2(0,0), size-1);
            float lit = receiverDepth <= DirectionalShadowMap.Load(int3(pixel,0)) ? 1.0 : 0.0;
            sum += lit * (i ? weight.x : 1.0-weight.x) * (j ? weight.y : 1.0-weight.y);
        }
        return sum;
    }
    [branch] if (taps == 9.0 || (taps == 0.0 && atlas && ShadowCascadeCount < 3.0))
    {
        int2 center = int2(texelCoord);
        float sum = 0;
        [unroll] for (int j = -1; j <= 1; ++j)
        [unroll] for (int i = -1; i <= 1; ++i)
        {
            int2 pixel = origin + clamp(center + int2(i,j), int2(0,0), size-1);
            sum += receiverDepth <= DirectionalShadowMap.Load(int3(pixel,0)) ? 1.0 : 0.0;
        }
        return sum / 9.0;
    }
    // 5x5 sub-texel bilinear binomial [1, 3, 3, 1] PCF.
    int2 base = int2(floor(texelCoord));
    float2 f = texelCoord - float2(base);

    float wx[5];
    wx[0] = 1.0 - f.x;
    wx[1] = 3.0 - 2.0 * f.x;
    wx[2] = 3.0;
    wx[3] = 1.0 + 2.0 * f.x;
    wx[4] = f.x;

    float wy[5];
    wy[0] = 1.0 - f.y;
    wy[1] = 3.0 - 2.0 * f.y;
    wy[2] = 3.0;
    wy[3] = 1.0 + 2.0 * f.y;
    wy[4] = f.y;

    float visible = 0.0;
    [unroll]
    for (int dy = -2; dy <= 2; ++dy)
    {
        float rowSum = 0.0;
        [unroll]
        for (int dx = -2; dx <= 2; ++dx)
        {
            int2 tap = base + int2(dx, dy);
            if (atlas) tap = clamp(tap, int2(0,0), size - 1);
            float lit = (any(tap < 0) || any(tap >= size) ||
                receiverDepth <= DirectionalShadowMap.Load(int3(origin + tap, 0))) ? 1.0 : 0.0;
            rowSum += lit * wx[dx + 2];
        }
        visible += rowSum * wy[dy + 2];
    }
    return visible * (1.0 / 64.0);
}

float DirectionalShadowVisibility(float3 worldPosition, float3 worldNormal, float3 lightDir)
{
    [branch] if (ShadowEnabled < 0.5) return 1.0;
    float z = dot(float4(worldPosition, 1.0), ShadowViewDepth);
    int level = 0;
    [branch] if (ShadowCascadeCount > 0.5)
    {
        level = DirectionalShadowLevel(z);
        if (level > 3 || level >= int(ShadowCascadeCount)) return 1.0;
    }
    float visibility = SampleDirectionalShadowLevel(worldPosition, worldNormal, lightDir, level);
    [branch] if (ShadowCascadeCount > 0.5 && z > ShadowBlendStarts[level])
    {
        float nextVisibility = 1.0;
        [branch] if (level < 3 && level + 1 < int(ShadowCascadeCount))
            nextVisibility = SampleDirectionalShadowLevel(worldPosition, worldNormal, lightDir, level + 1);
        return lerp(visibility, nextVisibility, smoothstep(ShadowBlendStarts[level], ShadowSplits[level], z));
    }
    return visibility;
}

float DirectionalShadowVisibility(float3 worldPosition)
{
    return DirectionalShadowVisibility(worldPosition, float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 1.0));
}
