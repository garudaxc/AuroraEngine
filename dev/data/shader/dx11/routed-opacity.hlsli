cbuffer MaterialParams : register(b2)
{
    float AlphaCutoff;
    float UseMaterialFactors;
    float MetallicFactor;
    float RoughnessFactor;
    float4 BaseColorFactor;
    float4 EmissiveFactor;
    float DisableShadowReceive;
    float NormalScale;
    float OcclusionStrength;
    float DrawLodLevel;
    float4 PaintTint;
    float4 GeometryEffects;
    float ShadowCoverageRed;
#ifdef GA_MOBILE_PBR_MATERIAL
    float MobileSolidMaterial;
#endif
};

Texture2D BaseTexture : register(t0);
SamplerState BaseSampler : register(s0);

float2 TextureUv(float2 uv)
{
    return float2(uv.x, 1.0 - uv.y);
}

void ClipRoutedOpacity(float2 uv)
{
    if (AlphaCutoff > 0.0)
    {
        const float alphaScale = UseMaterialFactors > 0.5 ? BaseColorFactor.a : 1.0;
        clip(BaseTexture.Sample(BaseSampler, TextureUv(uv)).a * alphaScale - AlphaCutoff);
    }
}

float3 DecodeTangentNormal(Texture2D normalMap, float2 uv)
{
    const float scale = NormalScale > 0.0 ? NormalScale : 1.0;
    const float2 xy = (normalMap.Sample(BaseSampler, uv).xy * 2.0 - 1.0) * scale;
    const float z = sqrt(saturate(1.0 - dot(xy, xy)));
    return float3(xy, z);
}
