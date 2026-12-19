#include "directional.hlsli"
#include "surface.hlsli"
#include "mesh-output.hlsli"
#include "directional-shadow.hlsli"
#include "environment.hlsli"

float4 Main(MeshVertexOutput input) : SV_TARGET
{
    float3 direct = DirectionalDiffuse(input.normal) * (DirectionalShadowVisibility(input.worldPosition, input.normal, LightDirection) / 3.14159265);
    float3 diffuse = SampleDiffuseEnvironment(normalize(input.normal));
    return float4(SurfaceColor(input.materialUv, input.checkerUv) * (diffuse + direct), 1.0);
}
