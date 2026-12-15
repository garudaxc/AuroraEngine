#ifndef GA_FOG_HLSLI
#define GA_FOG_HLSLI

#include "environment.hlsli"

cbuffer ViewParams_Fog : register(b5)
{
    float3 FogColor;
    float FogDensity;
    float FogStartDistance;
    float FogHeightFalloff;
    float FogHeightBase;
    float FogSkyBlend;
};

float3 ApplyAtmosphereFog(float3 linearColor, float3 worldPosition, float3 cameraPosition)
{
    [branch]
    if (FogDensity <= 0.0)
        return linearColor;

    float3 toWorld = worldPosition - cameraPosition;
    float distance = length(toWorld);
    float effectiveDistance = max(distance - FogStartDistance, 0.0);
    float heightDelta = max(worldPosition.z - FogHeightBase, 0.0);
    float heightAtten = exp(-heightDelta * max(FogHeightFalloff, 0.0));
    float opticalDepth = effectiveDistance * FogDensity * heightAtten;
    float fogFactor = saturate(1.0 - exp(-opticalDepth * opticalDepth));

    float3 ray = distance > 1e-5 ? (toWorld / distance) : float3(1.0, 0.0, 0.0);
    // Sample slightly at or above the horizon so downward ground rays blend seamlessly into the sky horizon.
    float3 skyRay = normalize(float3(ray.xy, max(ray.z, 0.02)));
    float3 skyRadiance = EnvironmentRadiance.SampleLevel(EnvironmentSampler, skyRay, 1.0).rgb;
    float3 fogRadiance = lerp(FogColor, skyRadiance, saturate(FogSkyBlend));
    return lerp(linearColor, fogRadiance, fogFactor);
}

#endif
