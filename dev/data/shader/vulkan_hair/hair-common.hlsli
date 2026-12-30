struct HairLamp
{
    float4 clipX, clipY, clipW, params;
    float4 positionInvRange, axisOuter, colorInner;
};

cbuffer ComputeParams : register(b0)
{
    float4 ClipX, ClipY, ClipW;
    float4 Eye;
    uint Width, Height, TilesX, TilesY;
    uint PointCount, Stride, Capacity, Phase;
    float Gloss, WidthScale, Brightness, Focal;
    uint DebugMode;
    float DepthScale, DepthBias, ShadowDensity;
    float4 HeadX, HeadY, HeadZ;
    float4 AccelX, AccelY, AccelZ;
    float Wind;
    uint GuideCount, DynamicPose, ShadowStep;
    // Shader reflection requires flat members in constant buffers.
    float4 LampX0, LampY0, LampW0, LampParams0, PositionRange0, AxisOuter0, ColorInner0;
    float4 LampX1, LampY1, LampW1, LampParams1, PositionRange1, AxisOuter1, ColorInner1;
};

float3 ToWorld(float3 p)
{
    float4 h = float4(p,1);
    return float3(dot(h,HeadX),dot(h,HeadY),dot(h,HeadZ));
}
float3 LocalVector(float3 v)
{
    return HeadX.xyz*v.x + HeadY.xyz*v.y + HeadZ.xyz*v.z;
}

struct GuideState
{
    float4 offset;
    float4 previous;
    float4 rotation;
    float4 derivative;
};

static const uint Side = 8;
// Screen.xy (pixels), positive camera distance, radius and sqrt-encoded HDR RGB.
float Radius(float4 p) { return (asuint(p.w) >> 24) * (1.0 / 64.0); }
float3 Radiance(float4 p)
{
    float3 c = float3((asuint(p.w) >> uint3(0,8,16)) & 255) / 255.0;
    return 12.0 * c * c;
}
