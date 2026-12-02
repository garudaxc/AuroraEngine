cbuffer ViewParams_DirectionalShadow : register(b3)
{
    float4x4 ShadowWorldToClip;
    float ShadowEnabled;
};

Texture2D<float> DirectionalShadowMap : register(t4);

float DirectionalShadowVisibility(float3 worldPosition)
{
    [branch]
    if (ShadowEnabled < 0.5)
        return 1.0;

    float4 clip = mul(float4(worldPosition, 1.0), ShadowWorldToClip);
    float3 projected = clip.xyz / clip.w;
    float2 uv = projected.xy * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv >= 1.0) || projected.z < 0.0 || projected.z > 1.0)
        return 1.0;

    uint width, height;
    DirectionalShadowMap.GetDimensions(width, height);
    int2 size = int2(width, height);
    int2 center = int2(uv * size);
    float receiverDepth = projected.z - 0.00025;
    float visible = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            int2 tap = center + int2(x, y);
            visible += any(tap < 0) || any(tap >= size) ||
                receiverDepth <= DirectionalShadowMap.Load(int3(tap, 0)) ? 1.0 : 0.0;
        }
    }
    return visible / 9.0;
}
