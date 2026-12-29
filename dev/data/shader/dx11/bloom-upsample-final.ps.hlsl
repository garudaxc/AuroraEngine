#define BLOOM_FINAL
#include "bloom-upsample.hlsli"

Texture2D Prefiltered : register(t1);

float4 Main(float4 position : SV_POSITION) : SV_TARGET
{
    // A storage texture cannot be the color attachment for fixed-function blending.
    float3 base = Prefiltered.Load(int3(position.xy, 0)).rgb;
    return float4(lerp(base, Upsample(position.xy), Scatter), 1.0);
}
