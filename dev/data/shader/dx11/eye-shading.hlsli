#ifndef GA_EYE_SHADING_HLSLI
#define GA_EYE_SHADING_HLSLI

#include "ibl-brdf.hlsli"
#include "environment.hlsli"

static const float EyePi = 3.14159265;
static const float CorneaIor = 1.376;
static const float CorneaF0 = 0.025; // ((1.376-1)/(1.376+1))^2

float3 EyeSafeNormalize(float3 v)
{
    return v * rsqrt(max(dot(v, v), 1e-12));
}

float EyeGGX(float ndoth, float roughness)
{
    float a = max(0.015, roughness);
    a *= a;
    float a2 = a * a;
    float d = 1.0 - ndoth * ndoth + ndoth * ndoth * a2;
    return a2 / max(EyePi * d * d, 1e-6);
}

float EyeSmith(float ndotv, float ndotl, float roughness)
{
    float a = max(0.015, roughness);
    a *= a;
    float a2 = a * a;
    float gv = ndotl * sqrt(ndotv * ndotv * (1.0 - a2) + a2);
    float gl = ndotv * sqrt(ndotl * ndotl * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-6);
}

// Refracts view vector from air into cornea (IOR 1.376) and offsets iris UV by recessed depth.
float2 ParallaxCorneaRefract(float2 uv, float3 viewTS, float irisHeight, float refractionDepth)
{
    float3 refracted = refract(-EyeSafeNormalize(viewTS), float3(0.0, 0.0, 1.0), 1.0 / CorneaIor);
    float depth = saturate(irisHeight) * refractionDepth;
    float2 offset = (refracted.xy / max(-refracted.z, 0.25)) * depth;
    return uv + offset;
}

float2 ScalePupilUv(float2 uv, float pupilScale, float irisRadius)
{
    float2 delta = uv - float2(0.5, 0.5);
    float dist = length(delta);
    if (dist < irisRadius && irisRadius > 1e-4)
    {
        float r = dist / irisRadius;
        float scaled = pow(saturate(r), clamp(pupilScale, 0.45, 2.2));
        return float2(0.5, 0.5) + (delta / max(dist, 1e-5)) * (scaled * irisRadius);
    }
    return uv;
}

// Concave iris caustics: light entering from one side focuses onto the opposite inner iris bowl.
float EyeIrisCaustics(float2 uv, float3 lightTS, float irisMask, float irisRadius)
{
    float2 centered = (uv - float2(0.5, 0.5)) / max(irisRadius, 1e-4);
    float r = length(centered);
    float2 dir = centered / max(r, 1e-4);
    float2 light2D = lightTS.xy;
    float opp = saturate(dot(dir, -normalize(light2D + 1e-5)));
    float ring = smoothstep(0.25, 0.72, r) * (1.0 - smoothstep(0.72, 1.0, r));
    return pow(opp, 2.2) * ring * irisMask * saturate(length(light2D) * 1.3 + 0.15);
}

float3 EvaluateCorneaSpecular(float3 N, float3 V, float3 L, float3 radiance, float roughness)
{
    float ndotl = saturate(dot(N, L));
    float ndotv = saturate(dot(N, V));
    if (ndotl <= 0.0 || ndotv <= 0.0)
        return 0.0;
    float3 H = EyeSafeNormalize(L + V);
    float ndoth = saturate(dot(N, H));
    float vdoth = saturate(dot(V, H));
    float F = CorneaF0 + (1.0 - CorneaF0) * pow(1.0 - vdoth, 5.0);
    return EyeGGX(ndoth, roughness) * EyeSmith(ndotv, ndotl, roughness) * F * radiance * ndotl;
}

#endif
