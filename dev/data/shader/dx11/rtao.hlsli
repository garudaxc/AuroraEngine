#ifndef GA_RTAO_HLSLI
#define GA_RTAO_HLSLI

cbuffer ViewParams_Rtao : register(b6)
{
    float RtaoEnabled;
    float RtaoStrength;
    float2 RtaoInvTargetSize;
};

Texture2D<float> ScreenAoMap : register(t9);

float SampleScreenAo(float2 pixelCoord)
{
    [branch]
    if (RtaoEnabled < 0.5)
        return 1.0;
    return saturate(ScreenAoMap.Load(int3(int2(pixelCoord), 0)).r);
}

#endif
