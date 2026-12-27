#include "directional.hlsli"
#include "multi-light.hlsli"
#include "pbr-vertex.hlsli"
#include "pbr-lighting.hlsli"
#include "fog.hlsli"
#include "routed-opacity.hlsli"
#include "rtao.hlsli"
#include "rt-shadow.hlsli"
#include "visualization.hlsli"

Texture2D NormalMap : register(t1);
Texture2D OrmMap : register(t2);
Texture2D EmissiveMap : register(t7);

float4 EvaluateForwardPbrPixel(PbrVertexOutput input, float4 instanceColor, bool isFrontFace)
{
    const float2 uv = TextureUv(input.uv0);
    float4 baseSample;
    [branch]
    if (PaintTint.a < -0.5)
    {
        // Each R8 glyph owns a 64x64 cell down to a 4x4 tail. Keep both
        // bilinear footprints in the same cell even from oblique views.
        uint width, height, levels;
        BaseTexture.GetDimensions(0, width, height, levels);
        const float footprint = max(length(ddx(uv)), length(ddy(uv))) * width;
        const float mip = clamp(log2(max(footprint, 1.0)) - 0.45, 0.0, float(levels - 1));
        const float cell = 64.0 / width;
        const float2 origin = floor(uv / cell) * cell;
        const float pad = 0.5 * exp2(ceil(mip)) / width;
        const float2 coord = clamp(uv, origin + pad, origin + cell - pad);
        baseSample = float4(1,1,1,BaseTexture.SampleLevel(BaseSampler, coord, mip).r);
    }
    else
        baseSample = BaseTexture.Sample(BaseSampler, uv);
    if (AlphaCutoff > 0.0)
    {
        const float alphaScale = UseMaterialFactors > 0.5 ? BaseColorFactor.a : 1.0;
        clip(baseSample.a * alphaScale - AlphaCutoff);
    }

    float3 base = baseSample.rgb;
    const float4 orm = OrmMap.Sample(BaseSampler, uv);
    const float aoStrength = UseMaterialFactors > 0.5 ? saturate(OcclusionStrength) : 1.0;
    float ao = lerp(1.0, orm.r, aoStrength);
    float roughness = orm.g;
    float metallic = orm.b;
    float3 emissive = EmissiveMap.Sample(BaseSampler, uv).rgb;
    float paint = min(orm.a, min(base.r, min(base.g,base.b)));
    if (any(GeometryEffects != 0))
    {
        const float4 masks = saturate(input.surfaceMasks);
        const float axis = GeometryEffects.x < 0 ? 1-masks.x : masks.x;
        const float wear = saturate(masks.y * GeometryEffects.y);
        const float dust = saturate(masks.z * GeometryEffects.z + axis * abs(GeometryEffects.x));
        base = lerp(lerp(base, float3(0.45,0.42,0.36), wear), float3(0.24,0.18,0.12), dust);
        metallic = lerp(metallic, 0.92, wear) * (1-dust);
        roughness = lerp(lerp(roughness, 0.32, wear), 0.92, dust);
        paint *= (1-wear)*(1-dust);
        ao *= 1 - masks.w * GeometryEffects.w;
    }
    if (PaintTint.a > 0.5)
        base = max(0, base + paint * (PaintTint.rgb * instanceColor.rgb - 1));
    else
        base *= instanceColor.rgb;
    if (UseMaterialFactors > 0.5)
    {
        base *= BaseColorFactor.rgb;
        metallic *= MetallicFactor;
        roughness *= RoughnessFactor;
        emissive *= EmissiveFactor.rgb;
    }

    float3 normal = NormalizeOrZero(input.normal) * (isFrontFace ? 1.0 : -1.0);
    if (abs(input.tangent.w) > 0.5)
    {
        float3 tangent = NormalizeOrZero(input.tangent.xyz - normal * dot(normal, input.tangent.xyz));
        if (dot(tangent, tangent) > 0.5)
        {
            float3 bitangent = cross(normal, tangent) * sign(input.tangent.w);
            const float3 mapped = DecodeTangentNormal(NormalMap, uv);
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
    float3 outputColor = SelectModelVisualizationColor(fogged, base, normal, satMetallic, satRoughness,
        materialAo, rtao, combinedAo, emissive, lighting.direct, lighting.indirect, lighting.shadowVisibility, DrawLodLevel);
    return float4(outputColor, 1.0);
}
