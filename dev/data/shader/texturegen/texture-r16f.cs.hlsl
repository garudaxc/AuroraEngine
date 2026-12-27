#include "texture-ops.hlsli"

#ifdef __spirv__
[[vk::image_format("r16f")]]
#endif
RWTexture2D<float> Result : register(u0);

[numthreads(8, 8, 1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    id.xy += DispatchOffset;
    if (any(id.xy >= Size)) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(Size);
    Result[id.xy] = Evaluate(uv).r;
}
