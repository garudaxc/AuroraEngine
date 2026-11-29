#include "directional.hlsli"
#include "surface.hlsli"
#include "mesh-output.hlsli"

float4 Main(MeshVertexOutput input) : SV_TARGET
{
    return EncodeDisplay(SurfaceColor(input.materialUv, input.checkerUv) * (0.32 + 0.68 * DirectionalDiffuse(input.normal)));
}
