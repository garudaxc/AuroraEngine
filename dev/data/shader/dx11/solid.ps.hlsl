#include "directional.hlsli"
#include "mesh-output.hlsli"

float4 Main(MeshVertexOutput input) : SV_TARGET
{
    return float4(0.32 + 0.48 * DirectionalDiffuse(input.normal), 1.0);
}
