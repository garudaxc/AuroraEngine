#include "pbr-pixel-common.hlsli"

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    return EvaluateForwardPbrPixel(input, float4(1.0, 1.0, 1.0, 1.0));
}
