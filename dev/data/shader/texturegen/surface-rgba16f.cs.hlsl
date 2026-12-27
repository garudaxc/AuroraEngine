#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Result : register(u0);
#include "surface-pack.hlsli"
