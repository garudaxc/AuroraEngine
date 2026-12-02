#include "directional.hlsli"
#include "surface.hlsli"
#include "mesh-output.hlsli"
#include "directional-shadow.hlsli"

float4 Main(MeshVertexOutput input) : SV_TARGET
{
    float3 direct = 0.68 * DirectionalDiffuse(input.normal) * DirectionalShadowVisibility(input.worldPosition);
    return EncodeDisplay(SurfaceColor(input.materialUv, input.checkerUv) * (0.32 + direct));
}
