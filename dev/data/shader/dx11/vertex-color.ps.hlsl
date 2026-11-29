#include "mesh-output.hlsli"

float4 Main(MeshVertexOutput input) : SV_TARGET
{
    return float4(input.color.rgb, 1.0);
}
