#include "atmosphere-common.hlsli"

cbuffer ComputeParams : register(b0)
{
    float4 SunAerosol;       // normalized direction to sun, aerosol scale
    float4 EnergyAltitude;   // top of atmosphere irradiance, observer height in km
    float4 AlbedoReference;  // ground albedo, lighting height in km
    float4 CameraRight;      // unit axis, tan(horizontal fov/2)
    float4 CameraUp;         // unit axis, tan(vertical fov/2)
    float4 CameraForward;    // unit axis, radial far corner in km
    float4 Grid;             // sky width/height, aerial slice count, IBL edge
    float4 Samples;          // sky steps, aerial steps, specular samples, reserved
};

#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Result : register(u0);

SamplerState AtmoClamp : register(s0);
Texture2D Transmission : register(t0);
Texture2D Multiple : register(t1);
