cbuffer ComputeParams : register(b0)
{
    uint Side;
    float InvTwoDx;
    float Threshold;
    float Amount;
    float2 Wind;
    float2 Padding;
};
StructuredBuffer<float4> Field : register(t0);
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Displacement : register(u0);
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Surface : register(u1);

float4 SampleField(uint2 p)
{
    p &= Side-1;
    return Field[p.y*Side+p.x];
}

[numthreads(8,8,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    uint2 p = id.xy;
    float4 wave = SampleField(p);
    float3 dx = (SampleField(p+uint2(1,0))-SampleField(p-uint2(1,0))).yzx*InvTwoDx;
    float3 dy = (SampleField(p+uint2(0,1))-SampleField(p-uint2(0,1))).yzx*InvTwoDx;
    dx.x += 1;
    dy.y += 1;
    float3 normal = cross(dx,dy);
    float J = normal.z;
    // Stabilize an almost folded crest without flipping its normal.
    float2 slope = clamp(-normal.xy/max(J,0.22),-3.0,3.0);
    // The far field needs a bounded, mip-filterable instantaneous cue. Temporal
    // whitecaps are evolved separately, after all FFT bands have been evaluated.
    float compression = max(1.0-J,-wave.w*0.88);
    float2 gradient = float2(dx.z,dy.z);
    float convex = (4.0*wave.x-SampleField(p+uint2(1,0)).x-SampleField(p-uint2(1,0)).x
                   -SampleField(p+uint2(0,1)).x-SampleField(p-uint2(0,1)).x)*InvTwoDx;
    float front = dot(gradient,Wind);
    float crest = smoothstep(0.004,0.082,convex) * (1.0-smoothstep(0.01,0.17,front));
    float foam = saturate(Amount * crest * smoothstep(Threshold-0.045,Threshold+0.095,compression));
    Displacement[p] = float4(wave.yzx,J);
    Surface[p] = float4(slope,foam,dot(slope,slope));
}
