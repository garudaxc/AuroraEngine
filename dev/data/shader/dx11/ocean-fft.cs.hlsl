// Two complex inverse transforms in parallel. The first recovers height
// and Dx, the second Dy and div(D). Both passes write a transpose so the
// second one runs on contiguous rows. H0 is already normalized in metres.
cbuffer ComputeParams : register(b0)
{
    uint Side;
    uint Bits;
    uint Column;
    float Time;
    float Choppiness;
    float DeltaK;
    float Transition;
    float Gain;
};
StructuredBuffer<float4> Source : register(t0);
StructuredBuffer<float4> Previous : register(t1);
RWStructuredBuffer<float4> Output : register(u0);

groupshared float4 Wave[256];
groupshared float2 Root[128];

float4 Evolve(uint2 p)
{
    uint index = p.y*Side + p.x;
    if (Column != 0) return Source[index];
    uint2 minus = (Side-p) & (Side-1);
    uint mirror = minus.y*Side + minus.x;
    float4 a = Source[index];
    float2 b = Source[mirror].xy;
    if (Transition < 1.0)
    {
        a.xy = lerp(Previous[index].xy,a.xy,Transition);
        b = lerp(Previous[mirror].xy,b,Transition);
    }
    float sn,cs;
    sincos(a.z*Time,sn,cs);
    // a(k) exp(-i wt) + conj(a(-k) exp(-i wt)).
    float2 h = Gain*float2(cs*(a.x+b.x) + sn*(a.y+b.y),cs*(a.y-b.y) - sn*(a.x-b.x));
    int2 mode = int2(p) - int2(p>=Side/2)*int(Side);
    float2 direction = float2(mode)*a.w;
    float k = dot(float2(mode),direction)*DeltaK;
    return float4(h*(1.0-Choppiness*direction.x),
        float2(-h.y,h.x)*(Choppiness*(direction.y-k)));
}

[numthreads(128,1,1)]
void Main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint count = Side >> 1;
    if (lane < count)
    {
        float s,c;
        sincos(6.28318530718*float(lane)/float(Side),s,c);
        Root[lane] = float2(c,s);
        uint reverse = reversebits(lane) >> (32-Bits);
        Wave[reverse] = Evolve(uint2(lane, group.x));
        Wave[reverse+1] = Evolve(uint2(lane+count, group.x));
    }
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint step = 1; step < Side; step <<= 1)
    {
        if (lane < count)
        {
            uint j = lane & (step-1);
            uint i = 2*(lane-j)+j;
            float2 w = Root[j*(count/step)];
            float4 a = Wave[i];
            float4 b = Wave[i+step];
            float4 t = w.x*b + w.y*b.yxwz*float4(-1,1,-1,1);
            Wave[i] = a+t;
            Wave[i+step] = a-t;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane < count)
    {
        Output[lane*Side+group.x] = Wave[lane];
        Output[(lane+count)*Side+group.x] = Wave[lane+count];
    }
}
