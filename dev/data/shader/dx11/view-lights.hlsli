#ifndef GA_VIEW_LIGHTS_HLSLI
#define GA_VIEW_LIGHTS_HLSLI
#include "multi-light.hlsli"

// The Android/Harmony packs (including their default profile) both define
// GA_MOBILE_REFLECTIONS. Do not change their resource layouts or DX11's.
#if defined(__spirv__) && !defined(GA_NO_LOCAL_SHADOWS) && !defined(GA_MOBILE_REFLECTIONS) && !defined(GA_MOBILE_RENDER)
#define GA_HAIR_SHADOW_RECEIVER
#include "hair-shadow.hlsli"
Texture2D<float> HairDepth0 : register(t16);
Texture2D<float4> HairTransmission0 : register(t17);
Texture2D<float> HairDepth1 : register(t18);
Texture2D<float4> HairTransmission1 : register(t19);
#endif

cbuffer ViewParams_Clusters : register(b10)
{
    float4 ClusterControl;  // mode (0 legacy, 1 modern, 2 compact point/spot, 3 skip zero), valid sun, clustered count, tile size
    float4 ClusterDepth;    // near, log2 scale, slices, mask words (-2 for compact)
    float4 ClusterView;     // camera forward, tile rows
    float4 LightReceiver;   // excluded layer bits, receive shadows, reserved
#ifdef GA_HAIR_SHADOW_RECEIVER
    float4 HairParams0, HairX0, HairY0, HairW0;
    float4 HairParams1, HairX1, HairY1, HairW1;
#endif
};
Texture2D<float4> ClusterLights : register(t12);
Texture2D<float> ClusterMasks : register(t13);

#ifndef GA_NO_LOCAL_SHADOWS
Texture2D<float> LocalShadowAtlas : register(t5);

float LocalShadowVisibility(uint index, float3 world, float3 normal, float3 L)
{
    // Clip matrix columns use exactly the same projection as the atlas caster.
    float4 tile = ClusterLights.Load(int3(10, index, 0)); // origin.xy, size, depth bias
    float4 x = ClusterLights.Load(int3(6, index, 0));
    float4 y = ClusterLights.Load(int3(7, index, 0));
    float4 z = ClusterLights.Load(int3(8, index, 0));
    float4 w = ClusterLights.Load(int3(9, index, 0));
    float normalBias = ClusterLights.Load(int3(4, index, 0)).w;
    float4 p = float4(world, 1);
    float worldTexel = 2.0 * dot(p,w) / (tile.z * max(length(y.xyz), 0.00001));
    p.xyz += normal * worldTexel * normalBias * (1.0 - 0.65 * saturate(dot(normal,L)));
    float4 clip = float4(dot(p,x), dot(p,y), dot(p,z), dot(p,w));
    if (clip.w <= 0.0) return 1.0;
    float3 ndc = clip.xyz / clip.w;
    if (any(abs(ndc.xy) >= 1.0) || ndc.z < 0 || ndc.z > 1.0) return 1.0;
    float2 uv = (ndc.xy * float2(0.5,-0.5) + 0.5) * tile.z - 0.5;
    int2 base = int2(floor(uv));
    float sum = 0;
    // Tent-filtered 3x3 PCF. Clamp every tap to this tile.
    [unroll] for (int j = 0; j < 4; ++j)
    [unroll] for (int i = 0; i < 4; ++i)
    {
        int2 tap = base + int2(i - 1, j - 1);
        float2 weight = min(1.0, 2.0 - abs(float2(tap) - uv));
        int2 xy = int2(tile.xy) + clamp(tap, int2(0,0), int2(tile.zz) - 1);
        sum += (ndc.z - tile.w <= LocalShadowAtlas.Load(int3(xy,0))) ? weight.x * weight.y : 0.0;
    }
    return sum / 9.0;
}
#endif

// Common to all BRDFs. A legacy rig uses only the first four slots. Forward+
// leaves directional lights there and enumerates the set bits of one cluster.
struct ViewLightIterator
{
    uint nextGlobal;
    uint groups;
    uint group;
    uint bits;
    int2 key;
};

bool ViewHasSun()
{
    return (ClusterControl.x < 0.5 || ClusterControl.y > 0.5) && PortraitLightPosType0.w < 0.5;
}

ViewLightIterator BeginViewLights(float3 relative, float2 pixel)
{
    ViewLightIterator it = (ViewLightIterator)0;
#ifndef GA_MOBILE_COMPACT
    [branch] if (ClusterControl.z > 0.5)
#endif
    {
        float z = max(dot(relative, ClusterView.xyz), ClusterDepth.x);
        uint layer = (uint)clamp(floor(log2(z / ClusterDepth.x) * ClusterDepth.y), 0.0, ClusterDepth.z - 1.0);
        uint2 tile = uint2(pixel / ClusterControl.w);
        it.key = int2(tile.x * (uint)abs(ClusterDepth.w), tile.y + layer * (uint)ClusterView.w);
        it.groups = (uint)ClusterMasks.Load(int3(it.key, 0));
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
#ifndef GA_MOBILE_COMPACT
        [branch] if (ClusterDepth.w < 0.0)
#endif
        {
            // Reuse group for packed slots and groups for their count. Slot 0 is valid.
            uint upper = (uint)ClusterMasks.Load(int3(it.key.x + 1, it.key.y, 0));
            it.group = (it.groups & 65535u) | (upper << 16u);
            it.groups >>= 16u;
        }
#endif
    }
    return it;
}

bool NextViewLight(inout ViewLightIterator it, float3 world, float3 eye, float3 normal,
    float sunVisibility, out PortraitLightSample ls, out float visibility, out bool firstGlobal)
{
    visibility = 1.0;
    firstGlobal = false;
    // Zero-filled legacy buffers receive all layers.
    uint receiver = 65535u ^ (uint)LightReceiver.x;
    [loop] while (it.nextGlobal < min((uint)(PortraitLightCount + 0.5), 4u))
    {
        uint i = it.nextGlobal++;
        uint mask;
        ls = EvaluatePortraitLight(i, world, mask);
        if (!(receiver & mask) || !any(ls.radiance > 0)) continue;
        firstGlobal = i == 0;
        if (firstGlobal && ViewHasSun()) visibility = sunVisibility;
        return true;
    }
    [loop] while ((it.bits | it.groups) != 0u)
    {
        uint index;
#if defined(GA_MOBILE_RENDER) && GA_MOBILE_RENDER
        [branch] if (ClusterDepth.w < 0.0)
        {
            index = it.group & 255u;
            it.group >>= 8u;
            --it.groups;
        }
        else
#endif
        {
            if (!it.bits)
            {
                it.group = firstbitlow(it.groups);
                it.groups &= (it.groups - 1u);
                it.bits = (uint)ClusterMasks.Load(int3(it.key.x + 1 + it.group, it.key.y, 0));
                if (!it.bits) continue;
            }
            index = it.group * 16u + firstbitlow(it.bits);
            it.bits &= (it.bits - 1u);
        }
        float4 shape = ClusterLights.Load(int3(3,index,0));
        if (!(receiver & ((uint)shape.w & 0xffffu))) continue;
        float4 pos = ClusterLights.Load(int3(0,index,0));
        float3 relative = world - eye;
        float3 delta = pos.xyz - relative;
        if (pos.w < 2.5 && dot(delta,delta) >= shape.z * shape.z) continue;
        float4 axis = ClusterLights.Load(int3(4,index,0));
        ls = EvaluateAnalyticLight(pos, ClusterLights.Load(int3(1,index,0)),
            ClusterLights.Load(int3(2,index,0)), shape, relative, axis.xyz);
        if (!any(ls.radiance > 0)) continue;
#ifndef GA_NO_LOCAL_SHADOWS
        [branch] if (axis.w >= 0 && LightReceiver.y > 0.5)
            visibility = LocalShadowVisibility(index, world, normal, ls.L);
#ifdef GA_HAIR_SHADOW_RECEIVER
        [branch] if (LightReceiver.y > 0.5 && visibility > 0.0)
        {
            float slot = float(index + 1u);
            float4 p = float4(world, 1);
            [branch] if (HairParams0.x == slot)
            {
                float3 clip = float3(dot(p, HairX0), dot(p, HairY0), dot(p, HairW0));
                float T = HairVisibility(HairDepth0, HairTransmission0, clip, HairParams0, false);
                visibility *= lerp(1.0, T, HairParams0.w);
            }
            else if (HairParams1.x == slot)
            {
                float3 clip = float3(dot(p, HairX1), dot(p, HairY1), dot(p, HairW1));
                float T = HairVisibility(HairDepth1, HairTransmission1, clip, HairParams1, false);
                visibility *= lerp(1.0, T, HairParams1.w);
            }
        }
#endif
#endif
        return true;
    }
    ls = (PortraitLightSample)0;
    return false;
}
#endif
