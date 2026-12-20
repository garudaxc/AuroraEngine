#ifndef GA_SKIN_SHADING_HLSLI
#define GA_SKIN_SHADING_HLSLI

#include "ibl-brdf.hlsli"
#include "environment.hlsli"

static const float SkinPi = 3.14159265;
static const float SkinF0 = 0.028; // Human skin IOR ~ 1.4

float3 SkinSafeNormalize(float3 v)
{
    return v * rsqrt(max(dot(v, v), 1e-12));
}

// Reoriented Normal Mapping (Barre-Brisebois & Hill).
float3 ReorientedNormalMap(float3 baseN, float3 detailN)
{
    float3 t = baseN + float3(0.0, 0.0, 1.0);
    float3 u = detailN * float3(-1.0, -1.0, 1.0);
    return SkinSafeNormalize(t * dot(t, u) / max(t.z, 1e-4) - u);
}

float SkinDistributionGGX(float ndoth, float roughness)
{
    float a = max(0.045, roughness);
    a *= a;
    float a2 = a * a;
    float d = 1.0 - ndoth * ndoth + ndoth * ndoth * a2;
    return a2 / max(SkinPi * d * d, 1e-6);
}

float SkinVisibilitySmith(float ndotv, float ndotl, float roughness)
{
    float a = max(0.045, roughness);
    a *= a;
    float a2 = a * a;
    float gv = ndotl * sqrt(ndotv * ndotv * (1.0 - a2) + a2);
    float gl = ndotv * sqrt(ndotl * ndotl * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-6);
}

float3 SkinFresnelSchlick(float vdoth, float3 f0)
{
    float t = pow(1.0 - saturate(vdoth), 5.0);
    return f0 + (1.0 - f0) * t;
}

float SkinCharlieD(float ndoth, float roughness)
{
    float a = max(0.05, roughness * roughness);
    float invA = 1.0 / a;
    float cos2h = ndoth * ndoth;
    float sin2h = max(1.0 - cos2h, 0.0078125);
    return (2.0 + invA) * pow(sin2h, invA * 0.5) / (2.0 * SkinPi);
}

float SkinDualLobeSpecular(float ndotv, float ndotl, float ndoth, float roughness,
    float oilLobeWeight, float oilRoughnessScale)
{
    float w = saturate(oilLobeWeight);
    float rBase = saturate(roughness);
    float rOil = clamp(roughness * oilRoughnessScale, 0.06, 0.85);
    float baseSpec = SkinDistributionGGX(ndoth, rBase) * SkinVisibilitySmith(ndotv, ndotl, rBase);
    float oilSpec = SkinDistributionGGX(ndoth, rOil) * SkinVisibilitySmith(ndotv, ndotl, rOil);
    return lerp(baseSpec, oilSpec, w);
}

struct SkinLightTerms
{
    float3 diffuse;
    float3 specular;
    float3 transmission;
    float3 sheen;
};

SkinLightTerms EvaluateSkinDirectLight(
    float3 baseColor,
    float3 geomNormal,
    float3 detailNormal,
    float3 viewDir,
    float3 lightDir,
    float3 radiance,
    float roughness,
    float cavity,
    float thickness,
    float curvature,
    float shadowVis,
    float oilLobeWeight,
    float oilRoughnessScale,
    float sssStrength,
    float transStrength,
    float sheenStrength,
    float sheenRoughness,
    Texture2D skinSssLut)
{
    SkinLightTerms terms;
    terms.diffuse = 0.0;
    terms.specular = 0.0;
    terms.transmission = 0.0;
    terms.sheen = 0.0;

    // Pre-Integrated SSS lookup uses softer geometric normal blended with detail normal.
    float3 sssNormal = SkinSafeNormalize(lerp(detailNormal, geomNormal, 0.55));
    float sssNdotL = dot(sssNormal, lightDir);
    float lutU = sssNdotL * 0.5 + 0.5;
    float lutV = saturate(curvature);
    float4 sssSample = skinSssLut.SampleLevel(LutSampler, float2(lutU, lutV), 0.0);
    float3 lambert = saturate(sssNdotL).xxx;
    float3 sssDiffuse = lerp(lambert, sssSample.rgb, saturate(sssStrength));

    // Warm hemoglobin bleed along the shadow penumbra.
    float3 shadowTint = lerp(float3(1.0, 0.42, 0.28), float3(1.0, 1.0, 1.0), shadowVis);
    float3 penumbraBleed = lerp(1.0.xxx, shadowTint, sssSample.a * 0.65 * saturate(sssStrength));
    terms.diffuse = (baseColor / SkinPi) * sssDiffuse * radiance * lerp(shadowVis, 1.0, 0.03) * penumbraBleed;

    // Dual-lobe GGX specular modulated by pore cavity.
    float ndotl = saturate(dot(detailNormal, lightDir));
    float ndotv = saturate(dot(detailNormal, viewDir));
    if (ndotl > 0.0 && ndotv > 0.0)
    {
        float3 H = SkinSafeNormalize(lightDir + viewDir);
        float ndoth = saturate(dot(detailNormal, H));
        float vdoth = saturate(dot(viewDir, H));
        float3 F = SkinFresnelSchlick(vdoth, SkinF0.xxx);
        float spec = SkinDualLobeSpecular(ndotv, ndotl, ndoth, roughness, oilLobeWeight, oilRoughnessScale);
        terms.specular = spec * F * radiance * ndotl * shadowVis * lerp(0.35, 1.0, saturate(cavity));

        // Peach-fuzz grazing sheen.
        float sheenD = SkinCharlieD(ndoth, sheenRoughness);
        float sheenVis = 1.0 / max(4.0 * (ndotl + ndotv - ndotl * ndotv), 0.08);
        terms.sheen = float3(1.0, 0.94, 0.90) * (sheenD * sheenVis * sheenStrength) * radiance * ndotl * shadowVis;
    }

    // Ear / nostril / lip back-scattering transmission.
    float3 transDir = SkinSafeNormalize(-(lightDir + geomNormal * 0.45));
    float backDot = pow(saturate(dot(viewDir, transDir)), 3.0);
    float wrapBack = saturate(-sssNdotL * 0.6 + 0.4);
    float3 transColor = float3(0.95, 0.28, 0.16);
    terms.transmission = transColor * baseColor * (backDot * 0.8 + wrapBack * 0.25) *
        saturate(thickness) * transStrength * radiance * lerp(0.35, 1.0, shadowVis);

    return terms;
}

float3 EvaluateSkinIndirect(
    float3 baseColor,
    float3 geomNormal,
    float3 detailNormal,
    float3 viewDir,
    float roughness,
    float ao,
    float cavity,
    float oilLobeWeight,
    float oilRoughnessScale,
    float sheenStrength,
    float sheenRoughness)
{
    float ndotv = saturate(dot(detailNormal, viewDir));
    float3 R = reflect(-viewDir, detailNormal);
    float3 diffEnv = SampleDiffuseEnvironment(SkinSafeNormalize(lerp(detailNormal, geomNormal, 0.5)));

    float3 brdfBase = SampleBrdfLut(ndotv, roughness);
    float3 specBase = SampleSpecularEnvironment(R, roughness) * (SkinF0 * brdfBase.x + brdfBase.y);

    float oilRough = clamp(roughness * oilRoughnessScale, 0.06, 0.85);
    float3 brdfOil = SampleBrdfLut(ndotv, oilRough);
    float3 specOil = SampleSpecularEnvironment(R, oilRough) * (SkinF0 * brdfOil.x + brdfOil.y);

    float3 specIbl = lerp(specBase, specOil, saturate(oilLobeWeight)) * lerp(0.45, 1.0, saturate(cavity));
    float sheenDfg = SampleBrdfLut(ndotv, sheenRoughness).z;
    float3 sheenIbl = diffEnv * float3(1.0, 0.94, 0.90) * sheenDfg * sheenStrength * 0.35;

    float3 kD = (1.0 - SkinFresnelSchlick(ndotv, SkinF0.xxx));
    float occ = saturate(ao) * lerp(0.55, 1.0, saturate(cavity));
    return (kD * baseColor * diffEnv + specIbl + sheenIbl) * occ;
}

#endif
