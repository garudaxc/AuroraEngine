#ifndef GA_CLUSTERED_LIGHTING_HLSLI
#define GA_CLUSTERED_LIGHTING_HLSLI
#include "view-lights.hlsli"

float3 ClusterHeat(float count)
{
    float t = saturate(log2(1.0 + count) / 6.0);
    return lerp(float3(0.0,0.025,0.15), float3(1.0,0.15,0.0), t) +
        float3(0.0, 0.7 * (1.0 - abs(2.0 * t - 1.0)), 0.0);
}

float3 EvaluateViewDirect(float3 base, float metallic, float roughness, float3 normal,
    float3 view, float3 world, float3 eye, float2 pixel, float3 defaultLight, float3 defaultRadiance,
    inout float shadowVisibility, out float affecting)
{
    float3 direct = 0.0;
    bool modern = ClusterControl.x > 0.5;
    uint globalCount = min((uint)(PortraitLightCount + 0.5), 4u);
    affecting = 0.0;
    if (!modern && globalCount == 0u)
        return EvaluatePbrDirect(base, metallic, roughness, normal, view,
            defaultLight, defaultRadiance) * shadowVisibility;
    if (!ViewHasSun()) shadowVisibility = 1.0;
    ViewLightIterator it = BeginViewLights(world - eye, pixel);
    PortraitLightSample light;
    float visibility;
    bool firstGlobal;
    [loop] while (NextViewLight(it, world, eye, normal, shadowVisibility, light, visibility, firstGlobal))
    {
        affecting += 1.0;
        float r = firstGlobal ? roughness : AreaLightRoughness(roughness, light.angularRadius);
        float3 contribution = EvaluatePbrDirect(base, metallic, r, normal, view, light.L, light.radiance);
        if (firstGlobal && modern && ViewHasSun()) contribution *= AtmosphereSunTransmittance();
        direct += contribution * visibility;
    }
    return direct;
}
#endif
