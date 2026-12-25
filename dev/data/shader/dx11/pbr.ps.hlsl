#include "pbr-pixel-common.hlsli"

float4 Main(PbrVertexOutput input, bool isFrontFace : SV_IsFrontFace) : SV_TARGET
{
    return EvaluateForwardPbrPixel(input, float4(1.0, 1.0, 1.0, 1.0), isFrontFace);
}
