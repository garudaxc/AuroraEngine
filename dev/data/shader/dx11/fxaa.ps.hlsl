cbuffer ViewParams_Fxaa : register(b0)
{
    float4 ViewportPixels;
};

Texture2D SceneColor : register(t0);
SamplerState SceneSampler : register(s0);

float3 SampleScene(float2 pixel, float2 inverseSize)
{
    // Clamp to texel centers so bilinear taps never cross the viewport boundary.
    float2 inside = clamp(pixel, ViewportPixels.xy + 0.5, ViewportPixels.zw - 0.5);
    return SceneColor.SampleLevel(SceneSampler, inside * inverseSize, 0.0).rgb;
}

float Luma(float3 color)
{
    return dot(color, float3(0.299, 0.587, 0.114));
}

float4 Main(float4 position : SV_POSITION) : SV_TARGET
{
    uint width, height;
    SceneColor.GetDimensions(width, height);
    float2 inverseSize = rcp(float2(width, height));
    float2 pixel = position.xy;
    float4 center = SceneColor.Load(int3(int2(pixel), 0));
    float nw = Luma(SampleScene(pixel + float2(-1, -1), inverseSize));
    float ne = Luma(SampleScene(pixel + float2(1, -1), inverseSize));
    float sw = Luma(SampleScene(pixel + float2(-1, 1), inverseSize));
    float se = Luma(SampleScene(pixel + float2(1, 1), inverseSize));
    float middle = Luma(center.rgb);
    float lo = min(middle, min(min(nw, ne), min(sw, se)));
    float hi = max(middle, max(max(nw, ne), max(sw, se)));
    if (hi - lo < max(0.0625, hi * 0.125))
        return center;

    // Estimate the edge direction from the luma gradient, then filter along the edge.
    float2 direction = float2((sw + se) - (nw + ne), (nw + sw) - (ne + se));
    float reduction = max((nw + ne + sw + se) * (0.25 / 8.0), 1.0 / 128.0);
    direction = clamp(direction / (min(abs(direction.x), abs(direction.y)) + reduction), -8.0, 8.0);
    float3 inner = 0.5 * (SampleScene(pixel - direction / 6.0, inverseSize) +
                          SampleScene(pixel + direction / 6.0, inverseSize));
    float3 wider = 0.5 * inner + 0.25 * (SampleScene(pixel - direction * 0.5, inverseSize) +
                                        SampleScene(pixel + direction * 0.5, inverseSize));
    float widerLuma = Luma(wider);
    return float4(widerLuma < lo || widerLuma > hi ? inner : wider, center.a);
}
