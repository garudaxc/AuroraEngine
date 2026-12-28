#ifndef GA_CLUSTERED_LIGHTING_HLSLI
#define GA_CLUSTERED_LIGHTING_HLSLI
#include "multi-light.hlsli"

// Public PBR paths only. DigitalHuman uses these texture slots independently.
cbuffer ViewParams_Clusters : register(b10)
{
    float4 ClusterControl; // M3 lighting, valid sun, clustered light count, tile size
    float4 ClusterDepth;   // near, log2 scale, slices, mask words (-2 for compact)
    float4 ClusterView;    // camera forward, tile rows
};
Texture2D<float4> ClusterLights : register(t12);
Texture2D<float> ClusterMasks : register(t13);

float3 ClusterHeat(float count)
{
    float t = saturate(log2(1.0 + count) / 6.0);
    return lerp(float3(0.0,0.025,0.15), float3(1.0,0.15,0.0), t) +
        float3(0.0, 0.7 * (1.0 - abs(2.0 * t - 1.0)), 0.0);
}

void AddClusterLight(uint index, float3 relative, float3 base, float metallic, float roughness,
    float3 normal, float3 view, inout float3 direct)
{
    float4 posType = ClusterLights.Load(int3(0, index, 0));
    float4 spotRange = ClusterLights.Load(int3(3, index, 0));
    float3 delta = posType.xyz - relative;
    if (dot(delta, delta) >= spotRange.z * spotRange.z) return;
    PortraitLightSample light = EvaluateAnalyticLight(posType,
        ClusterLights.Load(int3(1, index, 0)), ClusterLights.Load(int3(2, index, 0)), spotRange, relative);
    direct += EvaluatePbrDirect(base, metallic, AreaLightRoughness(roughness, light.angularRadius),
        normal, view, light.L, light.radiance);
}

float3 EvaluateViewDirect(float3 base, float metallic, float roughness, float3 normal,
    float3 view, float3 world, float3 eye, float2 pixel, float3 defaultLight, float3 defaultRadiance,
    inout float shadowVisibility, out float affecting)
{
    float3 direct = 0.0;
    bool modern = ClusterControl.x > 0.5;
    uint globalCount = min((uint)(PortraitLightCount + 0.5), 4u);
    affecting = (float)globalCount;
    if (!modern && globalCount == 0u)
        return EvaluatePbrDirect(base, metallic, roughness, normal, view,
            defaultLight, defaultRadiance) * shadowVisibility;
    bool sun = (!modern || ClusterControl.y > 0.5) && PortraitLightPosType0.w < 0.5;
    if (!sun) shadowVisibility = 1.0;
    [loop] for (uint i = 0u; i < globalCount; ++i)
    {
        PortraitLightSample light = EvaluatePortraitLight(i, world);
        float r = i == 0u ? roughness : AreaLightRoughness(roughness, light.angularRadius);
        float3 contribution = EvaluatePbrDirect(base, metallic, r, normal, view, light.L, light.radiance);
        if (i == 0u && sun)
        {
            contribution *= shadowVisibility;
            if (modern) contribution *= AtmosphereSunTransmittance();
        }
        direct += contribution;
    }

    [branch] if (ClusterControl.z > 0.5)
    {
        float3 relative = world - eye;
        float z = max(dot(relative, ClusterView.xyz), ClusterDepth.x);
        uint layer = (uint)clamp(floor(log2(z / ClusterDepth.x) * ClusterDepth.y), 0.0, ClusterDepth.z - 1.0);
        uint2 tile = uint2(pixel / ClusterControl.w);
        int2 key = int2(tile.x * (uint)abs(ClusterDepth.w), tile.y + layer * (uint)ClusterView.w);
        uint groups = (uint)ClusterMasks.Load(int3(key, 0));
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
        [branch] if (ClusterDepth.w < 0.0)
        {
            // Both addresses are independent of the first fetch. The count is
            // separate from the slot bytes so slot zero is a normal light.
            uint upper = (uint)ClusterMasks.Load(int3(key.x + 1, key.y, 0));
            uint indices = (groups & 65535u) | (upper << 16u);
            uint count = groups >> 16u;
            affecting += (float)count;
            [loop] for (uint i = 0u; i < count; ++i)
            {
                AddClusterLight(indices & 255u, relative, base, metallic, roughness, normal, view, direct);
                indices >>= 8u;
            }
            return direct;
        }
        [loop] while (groups != 0u)
        {
            uint g = firstbitlow(groups);
            groups &= groups - 1u;
#else
        [loop] for (uint g = 0u; groups != 0u && g < 16u; ++g)
        {
            uint present = groups & 1u;
            groups >>= 1u;
            if (!present) continue;
#endif
            uint bits = (uint)ClusterMasks.Load(int3(key.x + 1 + g, key.y, 0));
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
            [loop] while (bits != 0u)
            {
                uint b = firstbitlow(bits);
                bits &= bits - 1u;
#else
            [loop] for (uint b = 0u; bits != 0u && b < 16u; ++b)
            {
                uint enabled = bits & 1u;
                bits >>= 1u;
                if (!enabled) continue;
#endif
                affecting += 1.0;
                AddClusterLight(g * 16u + b, relative, base, metallic, roughness, normal, view, direct);
            }
        }
    }
    return direct;
}
#endif
