#include "atmosphere-compute.hlsli"

[numthreads(8,8,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    float2 q = id.xy/float2(255,63);
    float h = q.y*q.y*100;
    float edge = AtmoHorizon(h);
    float mu = lerp(edge,1.0,q.x*q.x);
    bool ground;
    float len = AtmoBoundary(h,mu,ground);
    float3 tau = 0;
    float begin = 0;
    [loop] for (int i=0; i<96; ++i)
    {
        float u = (i+1)/96.0;
        float end = len * u*u;
        float3 r,sigma;
        float m;
        AtmoMedium(AtmoAltitude(h,mu,(begin+end)*0.5),SunAerosol.w,r,m,sigma);
        tau += sigma*(end-begin);
        begin = end;
    }
    Result[id.xy] = float4(exp(-tau),1);
}
