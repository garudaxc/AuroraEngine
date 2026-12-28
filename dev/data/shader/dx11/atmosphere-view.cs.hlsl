#include "atmosphere-compute.hlsli"

[numthreads(8,8,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(Grid.xy))) return;
    float3 sun = SunAerosol.xyz;
    float3 dir = AtmoSkyRay((id.xy+0.5)/Grid.xy,sun);
    float h = EnergyAltitude.w;
    bool ground;
    float d = AtmoBoundary(h,dir.z,ground);
    float3 S,T;
    AtmoIntegrate(Transmission,Multiple,AtmoClamp,h,dir,sun,EnergyAltitude.rgb,SunAerosol.w,d,(uint)Samples.x,S,T);
    if (ground)
    {
        float mu = ((AtmoR+h)*sun.z+d*dot(dir,sun))/AtmoR;
        float3 direct = AtmoSunT(Transmission,AtmoClamp,0,mu)*(saturate(mu)/AtmoPi);
        float3 diffuse = AtmoMulti(Multiple,AtmoClamp,0,mu);
        S += T*AlbedoReference.rgb*EnergyAltitude.rgb*(direct+diffuse);
    }
    Result[id.xy] = float4(min(S,65000.0),1);
}
