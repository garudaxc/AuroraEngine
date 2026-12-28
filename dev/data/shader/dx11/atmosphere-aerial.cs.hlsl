#include "atmosphere-compute.hlsli"

// Eight columns, one duplicated texel on all edges. The lower half holds T.
[numthreads(8,8,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    uint n = uint(Grid.z);
    uint2 size = uint2(n, n*9/16);
    uint2 tile = size+2;
    if (any(id.xy >= tile) || id.z >= n) return;
    float2 uv = saturate((float2(id.xy)-1.0)/float2(size-1));
    float2 xy = uv * float2(2,-2) + float2(-1,1);
    float3 dir = normalize(CameraForward.xyz + CameraRight.xyz*(xy.x*CameraRight.w)
                           + CameraUp.xyz*(xy.y*CameraUp.w));
    float u = id.z/float(n-1);
    float h = EnergyAltitude.w;
    bool ground;
    float d = min(CameraForward.w*u*u,AtmoBoundary(h,dir.z,ground));
    float3 S,T;
    AtmoIntegrate(Transmission,Multiple,AtmoClamp,h,dir,SunAerosol.xyz,EnergyAltitude.rgb,
                  SunAerosol.w,d,(uint)Samples.y,S,T);
    uint2 p = id.xy + uint2(id.z%8,id.z/8)*tile;
    Result[p] = float4(min(S,65000.0),1);
    Result[p + uint2(0,(n/8)*tile.y)] = float4(T,1);
}
