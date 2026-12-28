#include "directional.hlsli"
#include "directional-shadow.hlsli"
#include "view-lights.hlsli"
#include "pbr-vertex.hlsli"
#include "skin-shading.hlsli"

cbuffer MaterialParams : register(b2)
{
    float Roughness;
    float SssWrap;
    float Wetness;
    float Pad0;
};

Texture2D BaseTexture : register(t0);
Texture2D AmbientOcclusionMap : register(t8);
SamplerState BaseSampler : register(s0);

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    const float3 albedo = BaseTexture.Sample(BaseSampler, input.uv0).rgb;
    const float ao = saturate(AmbientOcclusionMap.Sample(BaseSampler, input.uv0).r);
    const float3 N = SkinSafeNormalize(input.normal);
    const float3 V = SkinSafeNormalize(CameraPosition - input.worldPosition);

    float3 direct = 0.0;
    ViewLightIterator it = BeginViewLights(input.worldPosition - CameraPosition, input.position.xy);
    const float sunVisibility = ViewHasSun() ? DirectionalShadowVisibility(input.worldPosition, N, PortraitLightDirRadius0.xyz) : 1.0;
    PortraitLightSample ls;
    float shadowVis;
    bool firstGlobal;
    [loop] while (NextViewLight(it, input.worldPosition, CameraPosition, N, sunVisibility, ls, shadowVis, firstGlobal))
    {
        float ndotl = dot(N, ls.L);
        float wrap = saturate((ndotl + SssWrap) / (1.0 + SssWrap));
        float3 diff = (albedo / SkinPi) * wrap * ls.radiance * shadowVis;
        float3 spec = 0.0;
        if (ndotl > 0.0)
        {
            float3 H = SkinSafeNormalize(ls.L + V);
            float ndoth = saturate(dot(N, H));
            float ndotv = saturate(dot(N, V));
            float r = clamp(Roughness, 0.06, 0.6);
            spec = SkinDistributionGGX(ndoth, r) * SkinVisibilitySmith(ndotv, saturate(ndotl), r) *
                0.045 * Wetness * ls.radiance * saturate(ndotl) * shadowVis;
        }
        direct += diff + spec;
    }

    float3 indirect = albedo * SampleDiffuseEnvironment(N) * ao;
    return float4((direct * lerp(0.45, 1.0, ao)) + indirect, 1.0);
}
