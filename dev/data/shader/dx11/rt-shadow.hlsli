#ifndef GA_RT_SHADOW_HLSLI
#define GA_RT_SHADOW_HLSLI

// Forward-pass bindings for the screen-space RT directional shadow map.
cbuffer ViewParams_RtShadow : register(b8)
{
    float RtShadowEnabled;
    float2 RtShadowInvTargetSize;
    float RtShadowPad0;
};

Texture2D<float> ScreenShadowMap : register(t10);

// Exact integer Load at SV_POSITION.xy avoids bilinear bleed across geometry edges.
// Returns 1.0 (fully lit) when RT shadows are disabled.
float SampleScreenShadow(float2 pixelCoord)
{
    [branch]
    if (RtShadowEnabled < 0.5)
        return 1.0;
    return saturate(ScreenShadowMap.Load(int3(int2(pixelCoord), 0)).r);
}

#endif
