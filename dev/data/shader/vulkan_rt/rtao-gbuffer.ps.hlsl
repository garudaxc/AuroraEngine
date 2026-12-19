#include "pbr-vertex.hlsli"
#include "routed-opacity.hlsli"

Texture2D NormalMap : register(t1);

float3 NormalizeOrZero(float3 v)
{
    return v * rsqrt(max(dot(v, v), 1e-12));
}

float4 Main(PbrVertexOutput input) : SV_TARGET
{
    ClipRoutedOpacity(input.uv0);
    const float2 uv = TextureUv(input.uv0);

    float3 normal = NormalizeOrZero(input.normal);
    if (abs(input.tangent.w) > 0.5)
    {
        float3 tangent = NormalizeOrZero(input.tangent.xyz - normal * dot(normal, input.tangent.xyz));
        if (dot(tangent, tangent) > 0.5)
        {
            float3 bitangent = cross(normal, tangent) * sign(input.tangent.w);
            const float3 mapped = NormalMap.Sample(BaseSampler, uv).xyz;
            float3 transformed = tangent * mapped.x + bitangent * mapped.y + normal * mapped.z;
            if (dot(transformed, transformed) > 1e-8)
                normal = NormalizeOrZero(transformed);
        }
    }
    return float4(normal, 1.0);
}
