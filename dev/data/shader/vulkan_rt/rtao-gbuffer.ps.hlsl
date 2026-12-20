// Shared RT G-Buffer pixel pass: writes world-space normal (RGB) and valid-geometry flag (A=1).
#include "pbr-vertex.hlsli"
#include "routed-opacity.hlsli"

Texture2D NormalMap : register(t1);

// NaN-safe normalize that keeps degenerate zero vectors finite.
float3 NormalizeOrZero(float3 v)
{
    return v * rsqrt(max(dot(v, v), 1e-12));
}

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    // Discard alpha-masked cutout pixels so they do not write G-Buffer normals/depth.
    ClipRoutedOpacity(input.uv0);
    const float2 uv = TextureUv(input.uv0);

    float3 normal = NormalizeOrZero(input.normal);
    if (abs(input.tangent.w) > 0.5)
    {
        // Gram-Schmidt re-orthogonalize tangent against interpolated vertex normal.
        float3 tangent = NormalizeOrZero(input.tangent.xyz - normal * dot(normal, input.tangent.xyz));
        if (dot(tangent, tangent) > 0.5)
        {
            float3 bitangent = cross(normal, tangent) * sign(input.tangent.w);
            // NormalMap is stored pre-decoded in signed tangent space (matches pbr.ps.hlsl).
            const float3 mapped = NormalMap.Sample(BaseSampler, uv).xyz;
            float3 transformed = tangent * mapped.x + bitangent * mapped.y + normal * mapped.z;
            if (dot(transformed, transformed) > 1e-8)
                normal = NormalizeOrZero(transformed);
        }
    }
    // A = 1.0 marks valid geometry vs cleared background (A = 0.0).
    return float4(normal, 1.0);
}
