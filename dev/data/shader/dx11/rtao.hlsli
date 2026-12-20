#ifndef GA_RTAO_HLSLI
#define GA_RTAO_HLSLI

// Forward-pass bindings for the screen-space RTAO map.
cbuffer ViewParams_Rtao : register(b6)
{
    float RtaoEnabled;
    float RtaoStrength;
    float2 RtaoInvTargetSize;
};

Texture2D<float> ScreenAoMap : register(t9);

// Exact integer Load at SV_POSITION.xy avoids bilinear bleed across geometry edges.
// Returns 1.0 (unoccluded) when RTAO is disabled.
float SampleScreenAo(float2 pixelCoord)
{
    [branch]
    if (RtaoEnabled < 0.5)
        return 1.0;
    return saturate(ScreenAoMap.Load(int3(int2(pixelCoord), 0)).r);
}

#endif
