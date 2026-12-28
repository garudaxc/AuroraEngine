#define GA_PHYSICAL_SKY 1
#include "directional.hlsli"
#include "pbr-lighting.hlsli"
#include "fog.hlsli"
#include "rtao.hlsli"
#include "rt-shadow.hlsli"
#include "visualization.hlsli"
#include "clustered-lighting.hlsli"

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
    const float3 normal = float3(0.0, 0.0, 1.0);
    const float satMetallic = saturate(GroundMetallic);
    const float satRoughness = saturate(GroundRoughness);
    const float materialAo = 1.0;
    const float rtao = SampleScreenAo(input.position.xy);
    const float combinedAo = materialAo * lerp(1.0, rtao, saturate(RtaoStrength));
    const float shadowVisibility = RtShadowEnabled > 0.5
        ? SampleScreenShadow(input.position.xy)
        : DirectionalShadowVisibility(input.worldPosition, normal, lightDir);
    PbrLightingResult lighting = EvaluatePbrDetailed(albedo, satMetallic, satRoughness,
        normal, viewDir, lightDir, DirectionalRadiance(), input.worldPosition, combinedAo, shadowVisibility);

    float affecting = 1.0;
    if (ClusterControl.x > 0.5)
        lighting.direct = EvaluateViewDirect(albedo, satMetallic, satRoughness, normal, viewDir,
            input.worldPosition, CameraPosition, input.position.xy, lightDir, DirectionalRadiance(),
            lighting.shadowVisibility, affecting);
    float3 fogged = ApplyAtmosphereFog(lighting.indirect + lighting.direct, input.worldPosition, CameraPosition);
    float3 outputColor = SelectVisualizationColor(fogged, albedo, normal, satMetallic, satRoughness,
        materialAo, rtao, combinedAo, float3(0.0, 0.0, 0.0), lighting.direct, lighting.indirect,
        lighting.shadowVisibility);
    if ((int)(RenderVizMode + 0.5) == 15) outputColor = ClusterHeat(affecting);
    if (ShadowDebugMode > 0.5)
        outputColor = DirectionalShadowDebug(input.worldPosition, lighting.shadowVisibility);
    return float4(outputColor, 1.0);
}
