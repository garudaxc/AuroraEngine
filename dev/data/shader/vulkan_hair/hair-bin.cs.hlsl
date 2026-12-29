#include "hair-common.hlsli"

StructuredBuffer<float4> Projected : register(t0);
RWStructuredBuffer<uint4> Tiles : register(u0);
RWStructuredBuffer<uint> References : register(u1);

[numthreads(128,1,1)]
void Main(uint i : SV_DispatchThreadID)
{
    if (i >= PointCount || (i+1)%Stride == 0) return;
    float4 a = Projected[i], b = Projected[i+1];
    if (min(a.z,b.z) <= Eye.w) return;

    // Walk tile rows/columns along the dominant axis. Clip the strip to
    // each slab before covering the secondary axis, even in extreme zoom.
    float2 delta = b.xy - a.xy;
    bool flip = abs(delta.y) > abs(delta.x);
    float2 start = flip ? a.yx : a.xy;
    float2 d = flip ? delta.yx : delta;
    if (abs(d.x) < 1e-5) return;
    float r = 1.5*max(Radius(a),Radius(b)) + 1.0;
    int2 limit = flip ? int2(TilesY,TilesX) : int2(TilesX,TilesY);
    int first = max(0,int(floor((start.x+min(0.0,d.x))/Side)));
    int last = min(limit.x-1,int(floor((start.x+max(0.0,d.x))/Side)));
    for (int x = first; x <= last; ++x)
    {
        float2 t = saturate((float2(x,x+1)*Side - start.x)/d.x);
        float2 v = start.y + d.y*t;
        int low = max(0,int(floor((min(v.x,v.y)-r)/Side)));
        int high = min(limit.y-1,int(floor((max(v.x,v.y)+r)/Side)));
        float2 z = a.z + (b.z-a.z)*t;
        for (int y = low; y <= high; ++y)
        {
            uint tile = 1 + (flip ? x*TilesX+y : y*TilesX+x);
            uint slot;
            InterlockedAdd(Tiles[tile].x,1,slot);
            if (Phase == 0)
            {
                InterlockedMin(Tiles[tile].y,asuint(min(z.x,z.y)));
            }
            else
            {
                uint dst = Tiles[tile].w + slot;
                if (dst < Capacity) References[dst] = i;
            }
        }
    }
}
