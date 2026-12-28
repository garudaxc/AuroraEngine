#include "atmosphere-compute.hlsli"

// One group per LUT cell. Fibonacci directions integrate a unit solar
// source and the isotropic return fraction for successive scattering orders.
groupshared float3 Sources[64];
groupshared float3 Returns[64];

[numthreads(64,1,1)]
void Main(uint3 cell : SV_GroupID, uint i : SV_GroupIndex)
{
    float h0 = 100 * (cell.y/31.0) * (cell.y/31.0);
    float muSun = cell.x/15.5 - 1;
    float z = (i+0.5)/32.0 - 1;
    float mu = z*muSun + sqrt(saturate(1-z*z)*saturate(1-muSun*muSun))*cos(i*2.39996323);
    bool ground;
    float len = AtmoBoundary(h0,z,ground);
    float3 T = 1, L = 0, feedback = 0;
    float begin = 0;
    [loop] for (int j=0; j<24; ++j)
    {
        float u = (j+1)/24.0;
        float end = len*u*u;
        float d = (begin+end)*0.5;
        float h = AtmoAltitude(h0,z,d);
        float localSun = ((AtmoR+h0)*muSun + d*mu)/(AtmoR+h);
        float3 r,sigma;
        float m;
        AtmoMedium(h,SunAerosol.w,r,m,sigma);
        float3 dt = exp(-sigma*(end-begin));
        float3 scatter = T*(1-dt)*(r+m)/max(sigma,1e-9);
        L += scatter * AtmoSunT(Transmission,AtmoClamp,h,localSun) / (4*AtmoPi);
        feedback += scatter;
        T *= dt;
        begin = end;
    }
    if (ground)
    {
        float muG = ((AtmoR+h0)*muSun + len*mu)/AtmoR;
        float3 bounce = T*AlbedoReference.rgb;
        L += bounce * AtmoSunT(Transmission,AtmoClamp,0,muG) * (saturate(muG)/AtmoPi);
        feedback += bounce;
    }
    Sources[i] = L;
    Returns[i] = feedback;
    [unroll] for (uint stride=32; stride>0; stride>>=1)
    {
        GroupMemoryBarrierWithGroupSync();
        if (i < stride)
        {
            Sources[i] += Sources[i+stride];
            Returns[i] += Returns[i+stride];
        }
    }
    if (i == 0)
        Result[cell.xy] = float4(Sources[0] / max(64.0 - Returns[0], 0.64), 1);
}
