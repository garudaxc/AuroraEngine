// Average the first and second slope moments separately, together with
// whitecap coverage. Each 16x16 block produces four consecutive mip levels.
Texture2D<float4> Source : register(t0);
#ifdef __spirv__
#define OCEAN_HALF [[vk::image_format("rgba16f")]]
#else
#define OCEAN_HALF
#endif
OCEAN_HALF RWTexture2D<float4> Level1 : register(u0);
OCEAN_HALF RWTexture2D<float4> Level2 : register(u1);
OCEAN_HALF RWTexture2D<float4> Level3 : register(u2);
OCEAN_HALF RWTexture2D<float4> Level4 : register(u3);
groupshared float4 Tile[64];

float4 Average(uint i, uint stride)
{
    return (Tile[i]+Tile[i+stride]+Tile[i+stride*8]+Tile[i+stride*9])*0.25;
}

[numthreads(8,8,1)]
void Main(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    uint w,h;
    Source.GetDimensions(w,h);
    uint2 p = id.xy;
    int3 base = int3(p*2,0);
    // The final 128^2 reduction starts at 8^2 and ends at level 3.
    if (p.x < w/2 && p.y < h/2)
    {
        float4 a = (Source.Load(base) + Source.Load(base+int3(1,0,0))
            + Source.Load(base+int3(0,1,0)) + Source.Load(base+int3(1,1,0)))*0.25;
        Tile[lane] = a;
        Level1[p] = a;
    }
    GroupMemoryBarrierWithGroupSync();
    if ((lane&9)==0 && p.x < w/2 && p.y < h/2)
    {
        float4 b = Average(lane,1);
        Tile[lane] = b;
        Level2[p/2] = b;
    }
    GroupMemoryBarrierWithGroupSync();
    if ((lane&27)==0 && p.x < w/2 && p.y < h/2)
    {
        float4 c = Average(lane,2);
        Tile[lane] = c;
        Level3[p/4] = c;
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane==0 && w>=16)
        Level4[p/8] = Average(0,4);
}
