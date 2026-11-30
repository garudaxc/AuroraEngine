cbuffer ViewParams : register(b0)
{
    float4x4 ViewProjection;
    float3 LightDirection;
    float LightIntensity;
    float3 LightColor;
    float3 CameraPosition;
};
