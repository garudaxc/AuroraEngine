#ifndef GA_MULTI_LIGHT_HLSLI
#define GA_MULTI_LIGHT_HLSLI

cbuffer ViewParams_Lights : register(b9)
{
    float4 PortraitLightPosType0;
    float4 PortraitLightDirRadius0;
    float4 PortraitLightColorInt0;
    float4 PortraitLightSpotRange0;

    float4 PortraitLightPosType1;
    float4 PortraitLightDirRadius1;
    float4 PortraitLightColorInt1;
    float4 PortraitLightSpotRange1;

    float4 PortraitLightPosType2;
    float4 PortraitLightDirRadius2;
    float4 PortraitLightColorInt2;
    float4 PortraitLightSpotRange2;

    float4 PortraitLightPosType3;
    float4 PortraitLightDirRadius3;
    float4 PortraitLightColorInt3;
    float4 PortraitLightSpotRange3;

    float4 PortraitLightRight0;
    float4 PortraitLightRight1;
    float4 PortraitLightRight2;
    float4 PortraitLightRight3;
    float PortraitLightCount;
    float3 PortraitLightPad;
};

struct PortraitLightSample
{
    float3 L;
    float3 radiance;
    float angularRadius;
};

PortraitLightSample EvaluateAnalyticLight(float4 posType, float4 dirRad, float4 colInt,
    float4 spotRange, float3 worldPos, float3 emitterRight)
{
    PortraitLightSample result;
    result.angularRadius = clamp(dirRad.w, 0.01, 0.85);
    const float type = posType.w;
    if (type < 0.5)
    {
        // Directional light (direction points toward the light).
        result.L = normalize(dirRad.xyz);
        result.radiance = min(colInt.rgb * max(colInt.a, 0.0), 65504.0);
        return result;
    }

    float3 toLight = posType.xyz - worldPos;
    if (type > 2.5)
    {
        // Orthographic projector. All points inside the box see parallel rays.
        result.L = normalize(dirRad.xyz);
        float3 up = cross(result.L, emitterRight);
        float depth = dot(toLight, result.L);
        float2 offset = float2(dot(toLight, emitterRight), dot(toLight, up));
        bool inside = depth >= 0 && depth <= spotRange.z && all(abs(offset) <= spotRange.xy);
        result.radiance = inside ? min(colInt.rgb * max(colInt.a, 0.0), 65504.0) : 0.0;
        return result;
    }
    float distSq = max(dot(toLight, toLight), 1e-6);
    float dist = sqrt(distSq);
    result.L = toLight / dist;
    result.angularRadius = clamp(dirRad.w / max(dist, 0.05), 0.01, 0.85);

    const float range = max(spotRange.z, 0.05);
    const float rangeFactor = saturate(1.0 - pow(dist / range, 4.0));
    float atten = (rangeFactor * rangeFactor) / distSq;

    if (type > 1.5)
    {
        const float cd = dot(result.L, normalize(dirRad.xyz));
        const float spot = smoothstep(spotRange.y, max(spotRange.x, spotRange.y + 1e-4), cd);
        atten *= spot;
    }
    result.radiance = min(colInt.rgb * max(colInt.a, 0.0) * atten, 65504.0);
    return result;
}

PortraitLightSample EvaluatePortraitLight(uint index, float3 worldPos, out uint lightMask)
{
    float4 posType = PortraitLightPosType0;
    float4 dirRad = PortraitLightDirRadius0;
    float4 colInt = PortraitLightColorInt0;
    float4 spotRange = PortraitLightSpotRange0;

    if (index == 1u)
    {
        posType = PortraitLightPosType1;
        dirRad = PortraitLightDirRadius1;
        colInt = PortraitLightColorInt1;
        spotRange = PortraitLightSpotRange1;
    }
    else if (index == 2u)
    {
        posType = PortraitLightPosType2;
        dirRad = PortraitLightDirRadius2;
        colInt = PortraitLightColorInt2;
        spotRange = PortraitLightSpotRange2;
    }
    else if (index == 3u)
    {
        posType = PortraitLightPosType3;
        dirRad = PortraitLightDirRadius3;
        colInt = PortraitLightColorInt3;
        spotRange = PortraitLightSpotRange3;
    }

    lightMask = (uint)spotRange.w;
#ifdef GA_MOBILE_COMPACT
    // Only directionals occupy global slots on this Forward+ path.
    posType.w = 0.0;
#endif
    float3 right = index == 0 ? PortraitLightRight0.xyz : index == 1 ? PortraitLightRight1.xyz :
                   index == 2 ? PortraitLightRight2.xyz : PortraitLightRight3.xyz;
    return EvaluateAnalyticLight(posType, dirRad, colInt, spotRange, worldPos, right);
}

float AreaLightRoughness(float roughness, float angularRadius)
{
    return saturate(roughness + angularRadius * 0.22);
}

#endif
