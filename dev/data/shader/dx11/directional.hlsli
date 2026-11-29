#include "view.hlsli"

float3 DirectionalDiffuse(float3 normal)
{
    float3 n = normal * rsqrt(max(dot(normal, normal), 1e-12));
    float3 light = LightDirection * rsqrt(max(dot(LightDirection, LightDirection), 1e-12));
    return LightColor * LightIntensity * saturate(dot(n, light));
}
