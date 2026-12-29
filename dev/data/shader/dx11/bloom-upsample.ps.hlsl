#include "bloom-upsample.hlsli"

float4 Main(float4 position : SV_POSITION) : SV_TARGET
{
    return float4(Upsample(position.xy), 1.0);
}
