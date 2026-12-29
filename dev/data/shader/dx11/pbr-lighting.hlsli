#include "directional-shadow.hlsli"
#include "environment.hlsli"

float3 NormalizeOrZero(float3 v)
{
    return v * rsqrt(max(dot(v, v), 1e-12));
}

struct PbrLightingResult
{
    float3 direct;
    float3 indirect;
    float shadowVisibility;
};

float3 EvaluatePbrDirectPrepared(float3 baseColor, float metallic, float roughness, float3 normal,
    float3 view, float3 light, float3 radiance, float nv, float3 f0)
{
    const float pi = 3.14159265;
    float nl = saturate(dot(normal, light));
    if (nl <= 0.0 || nv <= 0.0)
        return 0.0;

    float3 halfVector = NormalizeOrZero(light + view);
    float nh = saturate(dot(normal, halfVector));
    float vh = saturate(dot(view, halfVector));
    float alpha = max(0.045, roughness);
    alpha *= alpha;
    float alphaSq = alpha * alpha;
    float d = 1.0 - nh * nh + nh * nh * alphaSq;
    float distribution = alphaSq / (pi * d * d);
    float geometryV = nl * sqrt(nv * nv * (1.0 - alphaSq) + alphaSq);
    float geometryL = nv * sqrt(nl * nl * (1.0 - alphaSq) + alphaSq);
    float visibility = 0.5 / max(geometryV + geometryL, 1e-6);
    float3 fresnel = f0 + (1.0 - f0) * pow(1.0 - vh, 5.0);
    float3 diffuse = (1.0 - fresnel) * (1.0 - metallic) * baseColor / pi;
    return (diffuse + distribution * visibility * fresnel) * radiance * nl;
}

float3 EvaluatePbrDirect(float3 baseColor, float metallic, float roughness, float3 normal,
    float3 view, float3 light, float3 radiance)
{
    return EvaluatePbrDirectPrepared(baseColor, metallic, roughness, normal, view, light, radiance,
        saturate(dot(normal, view)), lerp(0.04, baseColor, metallic));
}

PbrLightingResult EvaluatePbrDetailed(float3 baseColor, float metallic, float roughness, float3 normal,
    float3 view, float3 light, float3 radiance, float3 worldPosition, float ao, float shadowVisibility)
{
    PbrLightingResult result;
    float3 f0 = lerp(0.04, baseColor, metallic);
    float nv = saturate(dot(normal, view));
    float3 environmentFresnel = f0 + (max(1.0 - roughness, f0) - f0) * pow(1.0 - nv, 5.0);
    result.indirect = saturate(ao) * ((1.0 - environmentFresnel) * (1.0 - metallic) *
        baseColor * SampleDiffuseEnvironment(normal) +
        environmentFresnel * SampleSpecularEnvironment(reflect(-view, normal), roughness));
    result.shadowVisibility = shadowVisibility;
    result.direct = EvaluatePbrDirect(baseColor, metallic, roughness, normal, view, light, radiance) *
        result.shadowVisibility;
    return result;
}

PbrLightingResult EvaluatePbrDetailed(float3 baseColor, float metallic, float roughness, float3 normal,
    float3 view, float3 light, float3 radiance, float3 worldPosition, float ao)
{
    const float shadowVisibility = DirectionalShadowVisibility(worldPosition, normal, light);
    return EvaluatePbrDetailed(baseColor, metallic, roughness, normal, view, light, radiance,
        worldPosition, ao, shadowVisibility);
}

float3 EvaluatePbr(float3 baseColor, float metallic, float roughness, float3 normal,
    float3 view, float3 light, float3 radiance, float3 worldPosition, float ao)
{
    PbrLightingResult result = EvaluatePbrDetailed(baseColor, metallic, roughness, normal,
        view, light, radiance, worldPosition, ao);
    return result.indirect + result.direct;
}
