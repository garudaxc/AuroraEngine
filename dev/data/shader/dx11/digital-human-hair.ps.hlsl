#include "directional.hlsli"
#include "directional-shadow.hlsli"
#include "view-lights.hlsli"
#include "pbr-vertex.hlsli"
#include "hair-shading.hlsli"

cbuffer MaterialParams : register(b2)
{
    float AlphaCutoff;
    float ShiftR;
    float ShiftTRT;
    float PrimaryPower;
    float SecondaryPower;
    float SpecularStrength;
    float TransmissionStrength;
    float DebugViewMode;
    float3 HairTint;
    float Pad0;
};

Texture2D BaseTexture : register(t0);
Texture2D NormalMap : register(t1);
Texture2D HairData0 : register(t2); // R=Alpha, G=RootToTip, B=StrandID, A=AO
Texture2D HairFlowMap : register(t7); // RG=Tangent-space flow direction
SamplerState BaseSampler : register(s0);

float4 Main(PbrVertexOutput input, bool isFrontFace : SV_IsFrontFace) : SV_TARGET
{
    const float2 uv = input.uv0;
    const float4 data0 = HairData0.Sample(BaseSampler, uv);
    const float alpha = data0.r;
    clip(alpha - AlphaCutoff);

    const float rootToTip = data0.g;
    const float strandId = data0.b;
    const float hairAo = data0.a;

    const float3 baseColor = BaseTexture.Sample(BaseSampler, uv).rgb * HairTint *
        lerp(0.82, 1.18, strandId);

    float3 N = HairSafeNormalize(input.normal) * (isFrontFace ? 1.0 : -1.0);
    float3 T = float3(1.0, 0.0, 0.0);
    float3 B = float3(0.0, 1.0, 0.0);
    if (abs(input.tangent.w) > 0.5)
    {
        T = HairSafeNormalize(input.tangent.xyz - N * dot(N, input.tangent.xyz));
        B = cross(N, T) * sign(input.tangent.w);
    }
    // Flow follows the authored strand direction. A separate normal controls the
    // cross-strand highlight without rotating the entire ribbon.
    const float2 slope = NormalMap.Sample(BaseSampler, uv).rg * 2.0 - 1.0;
    N = HairSafeNormalize(N + (T * slope.x + B * slope.y) * 0.65);
    const float2 flowRaw = HairFlowMap.Sample(BaseSampler, uv).xy * 2.0 - 1.0;
    const float3 strandT = HairSafeNormalize(T * flowRaw.x + B * (abs(flowRaw.y) < 0.05 ? 1.0 : flowRaw.y));
    const float3 V = HairSafeNormalize(CameraPosition - input.worldPosition);

    float3 direct = 0.0;
    float keyShadow = 1.0;
    ViewLightIterator it = BeginViewLights(input.worldPosition - CameraPosition, input.position.xy);
    const float sunVisibility = ViewHasSun() ? DirectionalShadowVisibility(input.worldPosition, N, PortraitLightDirRadius0.xyz) : 1.0;
    PortraitLightSample ls;
    float shadowVis;
    bool firstGlobal;
    [loop] while (NextViewLight(it, input.worldPosition, CameraPosition, N, sunVisibility, ls, shadowVis, firstGlobal))
    {
        keyShadow = min(keyShadow, shadowVis);
        direct += EvaluateHairDirectLight(
            baseColor, N, strandT, V, ls.L, ls.radiance,
            rootToTip, strandId, hairAo, shadowVis,
            ShiftR + slope.x * 0.18, ShiftTRT + slope.x * 0.12, PrimaryPower, SecondaryPower,
            SpecularStrength, TransmissionStrength);
    }

    float3 indirect = EvaluateHairIndirect(baseColor, N, V, rootToTip, hairAo);
    float3 color = direct + indirect;

    const int debugMode = (int)round(DebugViewMode);
    if (debugMode == 1) color = baseColor;
    else if (debugMode == 2) color = strandT * 0.5 + 0.5;
    else if (debugMode == 4) color = hairAo.xxx;
    else if (debugMode == 8) color = keyShadow.xxx;

    return float4(color, 1.0);
}
