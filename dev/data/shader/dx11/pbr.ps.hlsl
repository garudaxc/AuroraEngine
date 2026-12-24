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

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    ClipRoutedOpacity(input.uv0);
    const float2 uv = TextureUv(input.uv0);
    const float3 base = BaseTexture.Sample(BaseSampler, uv).rgb;
    const float metallic = MetallicMap.Sample(BaseSampler, uv).r;
    const float roughness = RoughnessMap.Sample(BaseSampler, uv).r;
    const float ao = AmbientOcclusionMap.Sample(BaseSampler, uv).r;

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
    const float shadowVisibility = RtShadowEnabled > 0.5
        ? SampleScreenShadow(input.position.xy)
        : DirectionalShadowVisibility(input.worldPosition, normal, lightDir);
    const float3 viewDir = NormalizeOrZero(CameraPosition - input.worldPosition);
    PbrLightingResult lighting = EvaluatePbrDetailed(base, satMetallic, satRoughness, normal,
        viewDir, lightDir, DirectionalRadiance(), input.worldPosition, combinedAo, shadowVisibility);
    if (PortraitLightCount > 1.5)
    {
        const uint lightCount = min((uint)(PortraitLightCount + 0.5), 4u);
        for (uint li = 1u; li < lightCount; ++li)
        {
            const PortraitLightSample extra = EvaluatePortraitLight(li, input.worldPosition);
            const float extraRough = AreaLightRoughness(satRoughness, extra.angularRadius);
            lighting.direct += EvaluatePbrDirect(base, satMetallic, extraRough, normal, viewDir, extra.L, extra.radiance);
        }
    }
    const float3 emissive = EmissiveMap.Sample(BaseSampler, uv).rgb;
    float3 fogged = ApplyAtmosphereFog(lighting.indirect + lighting.direct + emissive,
        input.worldPosition, CameraPosition);
    float3 outputColor = SelectVisualizationColor(fogged, base, normal, satMetallic, satRoughness,
        materialAo, rtao, combinedAo, emissive, lighting.direct, lighting.indirect, lighting.shadowVisibility);
    return float4(outputColor, 1.0);
}
