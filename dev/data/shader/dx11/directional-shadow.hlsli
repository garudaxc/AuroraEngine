cbuffer ViewParams_DirectionalShadow : register(b3)
{
    float4x4 ShadowWorldToClip;
    float ShadowEnabled;
    float ShadowTexelWorldSize;
    float ShadowNormalBias;
    float ShadowDepthBias;
};

Texture2D<float> DirectionalShadowMap : register(t4);

float DirectionalShadowVisibility(float3 worldPosition, float3 worldNormal, float3 lightDir)
{
    [branch]
    if (ShadowEnabled < 0.5)
        return 1.0;

    float sinTheta = 0.0;
    float3 biasedPos = worldPosition;
    if (dot(worldNormal, worldNormal) > 0.25)
    {
        float3 n = worldNormal * rsqrt(max(dot(worldNormal, worldNormal), 1e-12));
        float3 l = lightDir * rsqrt(max(dot(lightDir, lightDir), 1e-12));
        float ndotl = saturate(dot(n, l));
        sinTheta = sqrt(saturate(1.0 - ndotl * ndotl));
        if (ShadowTexelWorldSize > 0.0)
            biasedPos += n * (ShadowNormalBias * ShadowTexelWorldSize * (0.35 + 0.65 * sinTheta));
    }

    float4 clip = mul(float4(biasedPos, 1.0), ShadowWorldToClip);
    float3 projected = clip.xyz / clip.w;
    float2 uv = projected.xy * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv >= 1.0) || projected.z < 0.0 || projected.z > 1.0)
        return 1.0;

    uint width, height;
    DirectionalShadowMap.GetDimensions(width, height);
    int2 size = int2(width, height);
    float baseBias = ShadowDepthBias > 0.0 ? ShadowDepthBias : 0.00025;
    float receiverDepth = projected.z - baseBias * (1.0 + 1.5 * sinTheta);

    // 5x5 sub-texel bilinear binomial [1, 3, 3, 1] PCF (exact C1 interpolation across texels).
    float2 texelCoord = uv * float2(size);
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
            float lit = (any(tap < 0) || any(tap >= size) ||
                receiverDepth <= DirectionalShadowMap.Load(int3(tap, 0))) ? 1.0 : 0.0;
            rowSum += lit * wx[dx + 2];
        }
        visible += rowSum * wy[dy + 2];
    }
    return visible * (1.0 / 64.0);
}

float DirectionalShadowVisibility(float3 worldPosition)
{
    return DirectionalShadowVisibility(worldPosition, float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 1.0));
}
