cbuffer ComputeParams : register(b0)
{
    float4 ClipX, ClipY, Volume, ClipW;
    float4 Eye;
    uint Width, Height, TilesX, TilesY;
    uint PointCount, Stride, Capacity, Phase;
    float Gloss, WidthScale, Brightness, Focal;
    uint DebugMode;
    float DepthScale, DepthBias, Padding;
    float4 HeadX, HeadY, HeadZ;
    float4 AccelX, AccelY, AccelZ;
    float Wind;
    uint GuideCount, DynamicPose, Reserved;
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
float3 ToLocal(float3 p)
{
    return LocalVector(p - float3(HeadX.w,HeadY.w,HeadZ.w));
}

struct GuideState
{
    float4 offset;
    float4 previous;
    float4 rotation;
    float4 derivative;
};

static const uint Side = 8;
StructuredBuffer<float> Transmission : register(t4);

float Bilinear(uint i, float2 f)
{
    return lerp(lerp(Transmission[i],Transmission[i+1],f.x),
                lerp(Transmission[i+96],Transmission[i+97],f.x),f.y);
}

float Softbox(float3 world)
{
    float3 p = (world-Volume.xyz)*Volume.w;
    if (any(p < 0) || any(p >= 95)) return 1;
    uint3 b = uint3(p);
    uint i = b.x + 96*(b.y+96*b.z);
    float3 f = frac(p);
    return lerp(Bilinear(i,f.xy),Bilinear(i+96*96,f.xy),f.z);
}
// Screen.xy (pixels), positive camera distance, radius and sqrt-encoded HDR RGB.
float Radius(float4 p) { return (asuint(p.w) >> 24) * (1.0 / 64.0); }
float3 Radiance(float4 p)
{
    float3 c = float3((asuint(p.w) >> uint3(0,8,16)) & 255) / 255.0;
    return 12.0 * c * c;
}
