#include "view.hlsli"

struct VertexOutput
{
    float4 position : SV_POSITION;
    float4 color : COLOR0;
};

VertexOutput Main(float4 position : POSITION, float4 color : COLOR0)
{
    VertexOutput output;
    output.position = mul(position, ViewProjection);
    // Keep lines attached to the surface while preserving occlusion.
    output.position.z -= 0.00001 * output.position.w;
    output.color = color;
    return output;
}
