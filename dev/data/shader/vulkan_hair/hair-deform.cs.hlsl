#include "hair-common.hlsli"

StructuredBuffer<float4> Fibres : register(t0);
StructuredBuffer<float4> Rest : register(t1);
StructuredBuffer<GuideState> State : register(t2);
StructuredBuffer<uint4> Binding : register(t3);
RWStructuredBuffer<float4> Result : register(u0);

float3 Rotate(float4 q, float3 v)
{
    return v + 2*cross(q.xyz,cross(q.xyz,v)+q.w*v);
}

void SampleGuide(uint i, float t, out float3 center, out float3 d, out float4 rot)
{
    GuideState a = State[i], b = State[i+1];
    center = lerp(Rest[i].xyz, Rest[i+1].xyz, t);
    // Cubic interpolation of displacement avoids kinks in moving highlights.
    d = lerp(a.offset.xyz,b.offset.xyz,t*t*(3-2*t))
        + t*(1-t)*((1-t)*a.derivative.xyz-t*b.derivative.xyz);
    rot = lerp(a.rotation,b.rotation,t);
}

[numthreads(128,1,1)]
void Main(uint id : SV_DispatchThreadID)
{
    if (id >= PointCount) return;
    if (DebugMode == 4)
    {
        float4 r = Rest[id];
        float3 d = 0;
        if (DynamicPose) d = State[id].offset.xyz;
        Result[2*id] = float4(r.xyz+d,.00042);
        Result[2*id+1] = float4(lerp(float3(.06,.82,1.6),float3(4,.26,.03),saturate(length(d)*24)),1);
        return;
    }
    uint4 link = Binding[id/Stride];
    float t = (id%Stride)*15.0/(Stride-1);
    uint k = min(14u,uint(t));
    float3 ca,cb,da,db;
    float4 qa,qb;
    SampleGuide(16*link.x+k,t-k,ca,da,qa);
    SampleGuide(16*link.y+k,t-k,cb,db,qb);
    float w = asfloat(link.z);
    float4 rotation = normalize(lerp(qa,qb,w));
    float4 p = Fibres[2*id], n = Fibres[2*id+1];
    float3 radial = p.xyz - lerp(ca,cb,w);
    p.xyz += lerp(da,db,w) + (Rotate(rotation,radial)-radial);
    n.xyz = Rotate(rotation,n.xyz);
    Result[2*id] = p;
    Result[2*id+1] = n;
}
