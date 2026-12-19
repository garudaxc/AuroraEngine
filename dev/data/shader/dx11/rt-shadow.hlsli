#ifndef GA_RT_SHADOW_HLSLI
#define GA_RT_SHADOW_HLSLI

cbuffer ViewParams_RtShadow : register(b8)
{
    float RtShadowEnabled;
    float2 RtShadowInvTargetSize;
    float RtShadowPad0;
};

Texture2D<float> ScreenShadowMap : register(t10);

float SampleScreenShadow(float2 pixelCoord)
{
    [branch]
    if (RtShadowEnabled < 0.5)
        return 1.0;
    return saturate(ScreenShadowMap.Load(int3(int2(pixelCoord), 0)).r);
}

#endif
