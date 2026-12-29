#include "hair-common.hlsli"

// x: count / cursor, y: nearest depth, z: padding, w: reference base.
RWStructuredBuffer<uint4> Tiles : register(u0);

[numthreads(128,1,1)]
void Main(uint i : SV_DispatchThreadID)
{
    if (i > TilesX*TilesY) return;
    if (Phase == 0)
        Tiles[i] = uint4(0,0x7f7fffff,0,0);
    else if (i != 0 && Tiles[i].x != 0)
    {
        uint base;
        InterlockedAdd(Tiles[0].x,Tiles[i].x,base);
        Tiles[i].w = base;
        Tiles[i].x = 0;
    }
}
