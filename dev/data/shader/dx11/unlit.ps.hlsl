#include "surface.hlsli"
#include "display.hlsli"
#include "mesh-output.hlsli"

float4 Main(MeshVertexOutput input) : SV_TARGET
{
    return EncodeDisplay(SurfaceColor(input.materialUv, input.checkerUv));
}
