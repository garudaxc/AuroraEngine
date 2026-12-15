#include "directional.hlsli"
#include "pbr-lighting.hlsli"
#include "fog.hlsli"

Texture2D BaseTexture : register(t0);
SamplerState BaseSampler : register(s0);

cbuffer MaterialParams : register(b2)
{
    float4 GroundPrimaryColor;
    float4 GroundSecondaryColor;
    float4 GroundGridColor;
    float GroundGridStrength;
    float GroundMetallic;
    float GroundRoughness;
    float GroundTextureScale;
    float GroundTextureBlend;
    float GroundPad0;
    float GroundPad1;
    float GroundPad2;
};

struct GroundVertexOutput
{
    float4 position : SV_POSITION;
    float3 worldPosition : TEXCOORD0;
};

float GridFactor(float2 coord, float lineWidth)
{
    float2 deriv = max(fwidth(coord), 1e-4);
    float2 grid = abs(frac(coord - 0.5) - 0.5) / deriv;
    float dist = min(grid.x, grid.y) / max(lineWidth, 0.5);
    float lineAlpha = 1.0 - min(dist, 1.0);
    float fade = saturate(1.0 - max(deriv.x, deriv.y) * 0.65);
    return lineAlpha * fade;
}

float4 Main(GroundVertexOutput input) : SV_TARGET
{
    float2 xy = input.worldPosition.xy;

    // Antialiased 1m checkerboard
    float2 derivCheck = max(fwidth(xy), 1e-4);
    float parity = frac(0.5 * (floor(xy.x) + floor(xy.y))) * 2.0;
    float checkFilter = saturate(max(derivCheck.x, derivCheck.y) * 1.4);
    float checkWeight = lerp(parity, 0.5, checkFilter);
    float3 albedo = lerp(GroundPrimaryColor.rgb, GroundSecondaryColor.rgb, checkWeight);

    // Optional procedural texture blend (e.g., TextureGen tileable ground)
    if (GroundTextureBlend > 0.001)
    {
        float3 texColor = BaseTexture.Sample(BaseSampler, xy * GroundTextureScale).rgb;
        albedo = lerp(albedo, texColor, saturate(GroundTextureBlend));
    }

    // Antialiased 1m minor & 5m major metric grid lines
    if (GroundGridStrength > 0.001)
    {
        float minorLine = GridFactor(xy, 1.0) * 0.35;
        float majorLine = GridFactor(xy * 0.2, 1.45) * 0.85;
        float gridMask = saturate(max(minorLine, majorLine) * GroundGridStrength);
        albedo = lerp(albedo, GroundGridColor.rgb, gridMask);
    }

    float3 viewDir = NormalizeOrZero(CameraPosition - input.worldPosition);
    float3 lightDir = NormalizeOrZero(LightDirection);
    float3 lit = EvaluatePbr(albedo, saturate(GroundMetallic), saturate(GroundRoughness),
        float3(0.0, 0.0, 1.0), viewDir, lightDir, DirectionalRadiance(), input.worldPosition, 1.0);

    float3 fogged = ApplyAtmosphereFog(lit, input.worldPosition, CameraPosition);
    return float4(fogged, 1.0);
}
