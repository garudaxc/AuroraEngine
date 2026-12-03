#include "directional.hlsli"
#include "mesh-output.hlsli"
#include "environment.hlsli"

float4 Main(MeshVertexOutput input) : SV_TARGET
{
    float3 diffuse = SampleDiffuseEnvironment(normalize(input.normal));
    return float4(0.55 * diffuse + 0.24 * DirectionalDiffuse(input.normal), 1.0);
}
