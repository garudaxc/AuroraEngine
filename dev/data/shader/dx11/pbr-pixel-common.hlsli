#include "directional.hlsli"
#include "multi-light.hlsli"
#include "pbr-vertex.hlsli"
#include "pbr-lighting.hlsli"
#include "fog.hlsli"
#include "routed-opacity.hlsli"
#include "rtao.hlsli"
#include "rt-shadow.hlsli"
#include "visualization.hlsli"

Texture2D BaseTexture : register(t0);
Texture2D NormalMap : register(t1);
Texture2D MetallicMap : register(t2);
Texture2D RoughnessMap : register(t3);
Texture2D EmissiveMap : register(t7);
Texture2D AmbientOcclusionMap : register(t8);

float4 EvaluateForwardPbrPixel(PbrVertexOutput input, float4 instanceColor)
{
    ClipRoutedOpacity(input.uv0);
    const float2 uv = TextureUv(input.uv0);
    float3 base = BaseTexture.Sample(BaseSampler, uv).rgb;
    float metallic = MetallicMap.Sample(BaseSampler, uv).r;
    float roughness = RoughnessMap.Sample(BaseSampler, uv).r;
    const float ao = AmbientOcclusionMap.Sample(BaseSampler, uv).r;
    float3 emissive = EmissiveMap.Sample(BaseSampler, uv).rgb;
    if (UseMaterialFactors > 0.5)
    {
        base *= BaseColorFactor.rgb;
        metallic *= MetallicFactor;
        roughness *= RoughnessFactor;
        emissive *= EmissiveFactor.rgb;
    }
    base *= instanceColor.rgb;

    float3 normal = NormalizeOrZero(input.normal);
    if (abs(input.tangent.w) > 0.5)
    {
        float3 tangent = NormalizeOrZero(input.tangent.xyz - normal * dot(normal, input.tangent.xyz));
        if (dot(tangent, tangent) > 0.5)
        {
            float3 bitangent = cross(normal, tangent) * sign(input.tangent.w);
            const float3 mapped = NormalMap.Sample(BaseSampler, uv).xyz;
            float3 transformed = tangent * mapped.x + bitangent * mapped.y + normal * mapped.z;
            if (dot(transformed, transformed) > 1e-8)
                normal = NormalizeOrZero(transformed);
        }
    }
    const float materialAo = saturate(ao);
    const float rtao = SampleScreenAo(input.position.xy);
    const float combinedAo = materialAo * lerp(1.0, rtao, saturate(RtaoStrength));
    const float satMetallic = saturate(metallic);
    const float satRoughness = saturate(roughness);
    const float3 lightDir = NormalizeOrZero(LightDirection);
    const float rawShadow = RtShadowEnabled > 0.5
        ? SampleScreenShadow(input.position.xy)
        : DirectionalShadowVisibility(input.worldPosition, normal, lightDir);
    const float shadowVisibility = DisableShadowReceive > 0.5 ? 1.0 : rawShadow;
    const float3 viewDir = NormalizeOrZero(CameraPosition - input.worldPosition);

    PbrLightingResult lighting;
    const float3 f0 = lerp(0.04, base, satMetallic);
    const float nv = saturate(dot(normal, viewDir));
    const float3 envFresnel = f0 + (max(1.0 - satRoughness, f0) - f0) * pow(1.0 - nv, 5.0);
    lighting.indirect = saturate(combinedAo) * ((1.0 - envFresnel) * (1.0 - satMetallic) *
        base * SampleDiffuseEnvironment(normal) +
        envFresnel * SampleSpecularEnvironment(reflect(-viewDir, normal), satRoughness));
    lighting.direct = 0.0;
    lighting.shadowVisibility = shadowVisibility;

    if (PortraitLightCount > 0.5)
    {
        const uint lightCount = min((uint)(PortraitLightCount + 0.5), 4u);
        for (uint li = 0u; li < lightCount; ++li)
        {
            const PortraitLightSample sampleLight = EvaluatePortraitLight(li, input.worldPosition);
            const float effRough = li == 0u ? satRoughness : AreaLightRoughness(satRoughness, sampleLight.angularRadius);
            float3 contrib = EvaluatePbrDirect(base, satMetallic, effRough, normal, viewDir,
                sampleLight.L, sampleLight.radiance);
            if (li == 0u && PortraitLightPosType0.w < 0.5)
                contrib *= shadowVisibility;
            lighting.direct += contrib;
        }
        if (PortraitLightPosType0.w >= 0.5)
            lighting.shadowVisibility = 1.0;
    }
    else
    {
        lighting.direct = EvaluatePbrDirect(base, satMetallic, satRoughness, normal, viewDir,
            lightDir, DirectionalRadiance()) * shadowVisibility;
    }
    float3 fogged = ApplyAtmosphereFog(lighting.indirect + lighting.direct + emissive,
        input.worldPosition, CameraPosition);
    float3 outputColor = SelectVisualizationColor(fogged, base, normal, satMetallic, satRoughness,
        materialAo, rtao, combinedAo, emissive, lighting.direct, lighting.indirect, lighting.shadowVisibility);
    return float4(outputColor, 1.0);
}
