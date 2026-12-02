#include "view.hlsli"
#include "pbr-vertex.hlsli"
#include "pbr-lighting.hlsli"
#include "display.hlsli"

cbuffer MaterialParams : register(b2)
{
    float4 BaseColor;
    float Metallic;
    float Roughness;
    // x/y/z/w enable the base, normal, metallic and roughness maps respectively.
    float4 PbrMaps;
    // x/y select metallic and roughness RGBA components, z selects glossiness inversion.
    float3 PbrChannels;
};

Texture2D BaseTexture : register(t0);
Texture2D NormalMap : register(t1);
Texture2D MetallicMap : register(t2);
Texture2D RoughnessMap : register(t3);
SamplerState BaseSampler : register(s0);

float2 TextureUv(float2 uv)
{
    return float2(uv.x, 1.0 - uv.y);
}

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    float3 base = BaseColor.rgb;
    if (PbrMaps.x > 0.5)
        base *= BaseTexture.Sample(BaseSampler, TextureUv(input.baseUv)).rgb;
    float metallic = Metallic;
    if (PbrMaps.z > 0.5)
        metallic *= MetallicMap.Sample(BaseSampler, TextureUv(input.metallicUv))[(uint)PbrChannels.x];
    float roughness = Roughness;
    if (PbrMaps.w > 0.5)
    {
        float sampleValue = RoughnessMap.Sample(BaseSampler, TextureUv(input.roughnessUv))[(uint)PbrChannels.y];
        roughness *= lerp(sampleValue, 1.0 - sampleValue, PbrChannels.z);
    }

    float3 normal = NormalizeOrZero(input.normal);
    if (PbrMaps.y > 0.5 && abs(input.tangent.w) > 0.5)
    {
        float3 tangent = NormalizeOrZero(input.tangent.xyz - normal * dot(normal, input.tangent.xyz));
        if (dot(tangent, tangent) > 0.5)
        {
            float3 bitangent = cross(normal, tangent) * sign(input.tangent.w);
            // Green points along the selected UV set's +V axis.
            float3 sampleNormal = NormalMap.Sample(BaseSampler, TextureUv(input.normalUv)).xyz;
            // Neutral XY in an 8-bit map is byte 128. Preserve a flat normal at sharp highlights.
            float3 mapped = float3(max((sampleNormal.xy * 255.0 - 128.0) / 127.0, -1.0),
                sampleNormal.z * 2.0 - 1.0);
            float3 transformed = tangent * mapped.x + bitangent * mapped.y + normal * mapped.z;
            if (dot(transformed, transformed) > 1e-8)
                normal = NormalizeOrZero(transformed);
        }
    }
    float3 linearColor = EvaluatePbr(base, saturate(metallic), saturate(roughness), normal,
        NormalizeOrZero(CameraPosition - input.worldPosition), NormalizeOrZero(LightDirection),
        LightColor * LightIntensity, input.worldPosition);
    return EncodeDisplay(linearColor);
}
