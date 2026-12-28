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
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
    // Compact point/spot lists without a local shadow atlas. Directionals are
    // the only lights in the global rig for an active Forward+ view.
    [branch] if (ClusterControl.x > 1.5)
    {
        uint receiver = 65535u ^ (uint)LightReceiver.x;
        [loop] for (uint i = 0u; i < globalCount; ++i)
        {
            uint mask;
            PortraitLightSample sun = EvaluatePortraitLight(i, world, mask);
            if (!(receiver & mask) || !any(sun.radiance > 0)) continue;
            affecting += 1.0;
            float r = i == 0u ? roughness : AreaLightRoughness(roughness, sun.angularRadius);
            float3 color = EvaluatePbrDirect(base, metallic, r, normal, view, sun.L, sun.radiance);
            if (i == 0u && ViewHasSun()) color *= shadowVisibility * AtmosphereSunTransmittance();
            direct += color;
        }
        float3 relative = world - eye;
        [loop] for (uint j = 0u; j < it.groups; ++j)
        {
            uint index = it.group & 255u;
            it.group >>= 8u;
            float4 pos = ClusterLights.Load(int3(0,index,0));
            float4 shape = ClusterLights.Load(int3(3,index,0));
            float3 delta = pos.xyz - relative;
            if (!(receiver & (uint)shape.w) || dot(delta,delta) >= shape.z * shape.z) continue;
            pos.w = clamp(pos.w, 1.0, 2.0);
            PortraitLightSample local = EvaluateAnalyticLight(pos, ClusterLights.Load(int3(1,index,0)),
                ClusterLights.Load(int3(2,index,0)), shape, relative, float3(0,0,0));
            affecting += any(local.radiance > 0) ? 1.0 : 0.0;
            direct += EvaluatePbrDirect(base, metallic, AreaLightRoughness(roughness, local.angularRadius),
                normal, view, local.L, local.radiance);
        }
        return direct;
    }
#endif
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
