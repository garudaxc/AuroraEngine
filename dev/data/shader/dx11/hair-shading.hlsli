#ifndef GA_HAIR_SHADING_HLSLI
#define GA_HAIR_SHADING_HLSLI

#include "environment.hlsli"

static const float HairPi = 3.14159265;

float3 HairSafeNormalize(float3 v)
{
    return v * rsqrt(max(dot(v, v), 1e-12));
}

float3 ShiftHairTangent(float3 T, float3 N, float shift)
{
    return HairSafeNormalize(T + N * shift);
}

float HairKajiyaSpecular(float3 T, float3 H, float power)
{
    float tdotH = dot(T, H);
    float sinTH = sqrt(max(1.0 - tdotH * tdotH, 0.0));
    float dirAtten = smoothstep(-1.0, 0.0, tdotH);
    return dirAtten * pow(sinTH, max(power, 1.0));
}

// Marschner-inspired dual-specular + TT transmission + multi-scatter diffuse approximation.
float3 EvaluateHairDirectLight(
    float3 baseColor,
    float3 N,
    float3 strandT,
    float3 V,
    float3 L,
    float3 radiance,
    float rootToTip,
    float strandId,
    float hairAo,
    float shadowVis,
    float shiftR,
    float shiftTRT,
    float primaryPower,
    float secondaryPower,
    float specStrength,
    float transmissionStrength)
{
    float3 H = HairSafeNormalize(L + V);
    float noise = (strandId - 0.5) * 0.22;
    float3 T_R = ShiftHairTangent(strandT, N, shiftR + noise);
    float3 T_TRT = ShiftHairTangent(strandT, N, shiftTRT + noise * 1.4);

    // Multi-scatter wrap diffuse (prevents backlit dark clumps).
    float ndotl = dot(N, L);
    float wrapDiffuse = saturate((ndotl + 0.55) / 1.55);
    float kajiyaDiff = sqrt(max(1.0 - dot(strandT, L) * dot(strandT, L), 0.0));
    float diffFactor = lerp(wrapDiffuse, kajiyaDiff, 0.35);
    float rootDark = lerp(0.52, 1.08, saturate(rootToTip));
    float3 diffuse = (baseColor / HairPi) * diffFactor * rootDark * radiance * lerp(0.32, 1.0, shadowVis);

    // Primary R lobe (achromatic cuticle reflection, shifted toward tip).
    float rSpec = HairKajiyaSpecular(T_R, H, primaryPower) * 0.35;
    float3 primaryTint = float3(1.0, 0.98, 0.95);

    // Secondary TRT lobe (saturated hair-colored internal reflection, shifted toward root).
    float trtSpec = HairKajiyaSpecular(T_TRT, H, secondaryPower) * 0.55;
    float3 secondaryTint = pow(max(baseColor, 0.002), 1.35) * 1.8 + 0.05;

    float frontMask = saturate(ndotl * 2.0 + 0.45);
    float3 specular = (primaryTint * rSpec + secondaryTint * trtSpec) * specStrength * radiance *
        frontMask * lerp(0.2, 1.0, shadowVis) * lerp(0.35, 1.0, saturate(hairAo));

    // Backlight transmission (TT lobe).
    float3 transColor = pow(max(baseColor, 0.01), 0.75) * float3(1.15, 0.92, 0.72);
    float backDot = pow(saturate(dot(V, -L)), 4.0);
    float3 transmission = transColor * backDot * transmissionStrength * radiance *
        lerp(0.25, 1.0, saturate(rootToTip)) * lerp(0.35, 1.0, shadowVis);

    return (diffuse + specular + transmission) * lerp(0.32, 1.0, saturate(hairAo));
}

float3 EvaluateHairIndirect(float3 baseColor, float3 N, float3 V, float rootToTip, float hairAo)
{
    float3 diffEnv = SampleDiffuseEnvironment(N);
    float3 specEnv = SampleSpecularEnvironment(reflect(-V, N), 0.38);
    float rootDark = lerp(0.45, 1.05, saturate(rootToTip));
    float occ = lerp(0.25, 1.0, saturate(hairAo));
    return (baseColor * diffEnv * 0.92 * rootDark + specEnv * 0.035 * (baseColor * 0.5 + 0.5)) * occ;
}

#endif
