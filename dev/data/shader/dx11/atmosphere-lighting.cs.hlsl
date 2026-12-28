#include "atmosphere-common.hlsli"

cbuffer ComputeParams : register(b0)
{
    float4 SunAerosol;
    float4 EnergyAltitude;
    float4 AlbedoReference;
    float4 CameraRight;
    float4 CameraUp;
    float4 CameraForward;
    float4 Grid;
    float4 Samples;
};
Texture2D ClearSky : register(t0);
Texture2D Transmission : register(t1);
SamplerState LinearClamp : register(s0);
SamplerState SkySampler : register(s1);
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Result : register(u0);

float3 CubeDirection(uint face, float2 uv)
{
    if (face == 0) return normalize(float3(1,-uv.y,-uv.x));
    if (face == 1) return normalize(float3(-1,-uv.y,uv.x));
    if (face == 2) return normalize(float3(uv.x,1,uv.y));
    if (face == 3) return normalize(float3(uv.x,-1,-uv.y));
    if (face == 4) return normalize(float3(uv.x,-uv.y,1));
    return normalize(float3(-uv.x,-uv.y,-1));
}

float3 Radiance(float3 dir)
{
    return ClearSky.SampleLevel(SkySampler,AtmoSkyUV(dir,SunAerosol.xyz),0).rgb;
}

float SH(uint k,float3 v)
{
    if (k == 0) return 0.282094791774;
    if (k == 1) return 0.488602511903*v.y;
    if (k == 2) return 0.488602511903*v.z;
    if (k == 3) return 0.488602511903*v.x;
    if (k == 4) return 1.092548430592*v.x*v.y;
    if (k == 5) return 1.092548430592*v.y*v.z;
    if (k == 6) return 0.315391565253*(3*v.z*v.z-1);
    if (k == 7) return 1.092548430592*v.x*v.z;
    return 0.546274215296*(v.x*v.x-v.y*v.y);
}

float SolidAngle(float2 corner, float width)
{
    float4 u = corner.xxxx + float4(0,width,0,width);
    float4 v = corner.yyyy + float4(0,0,width,width);
    return dot(atan(u*v*rsqrt(1.0+u*u+v*v)),float4(1,-1,-1,1));
}

float3 Filter(float3 n, float roughness)
{
    float3 t = normalize(cross(abs(n.z)<0.999 ? float3(0,0,1) : float3(1,0,0),n));
    float3 b = cross(n,t);
    float alpha = roughness*roughness;
    float3 sum = 0;
    float weights = 0;
    [loop] for (uint i=0; i<(uint)Samples.z; ++i)
    {
        float phi = (2.0*AtmoPi/Samples.z)*i;
        float v = (float)reversebits(i)*2.3283064365386963e-10;
        float z = sqrt((1-v)/(1+(alpha*alpha-1)*v));
        float3 halfDir = n*z + sqrt(saturate(1-z*z))*(t*cos(phi)+b*sin(phi));
        float3 l = 2*z*halfDir-n;
        float w = saturate(dot(n,l));
        sum += w * Radiance(l);
        weights += w;
    }
    return sum / max(weights,1e-6);
}

// Row zero is the SH/solar table. The other rows form a six-face atlas:
// one strip per roughness with one true neighbour texel around every face.
groupshared float3 Partial[64];
[numthreads(64,1,1)]
void Main(uint3 group : SV_GroupID, uint i : SV_GroupIndex)
{
    uint edge = uint(Grid.w);
    uint k = group.x;
    if (k < 9)
    {
        float3 sum = 0;
        float w = 2.0/edge;
        [loop] for (uint p=i; p<6*edge*edge; p+=64)
        {
            float2 corner = float2(p%edge,(p/edge)%edge)*w - 1;
            float3 dir = CubeDirection(p/(edge*edge),corner+w*0.5);
            sum += Radiance(dir)*(SH(k,dir)*SolidAngle(corner,w));
        }
        Partial[i] = sum;
        [unroll] for (uint stride=32; stride>0; stride>>=1)
        {
            GroupMemoryBarrierWithGroupSync();
            if (i<stride) Partial[i] += Partial[i+stride];
        }
        if (i==0)
        {
            float gain = k==0 ? 1.0 : (k<4 ? 2.0/3.0 : 0.25);
            Result[uint2(k,0)] = float4(clamp(gain*Partial[0],-65000.0,65000.0),1);
        }
        return;
    }
    if (k == 9)
    {
        if (i==0)
        {
            float h = AlbedoReference.w;
            float3 t = AtmoSunT(Transmission,LinearClamp,h,SunAerosol.z);
            Result[uint2(9,0)] = float4(t, SunAerosol.z >= AtmoHorizon(h) ? 1 : 0);
        }
        return;
    }
    uint p = (k-10)*64+i;
    uint n = edge;
    uint mip = 0;
    [loop] while (n>0 && p >= 6*(n+2)*(n+2))
    {
        p -= 6*(n+2)*(n+2);
        ++mip;
        n = n>>1;
    }
    if (!n) return;
    uint2 xy = uint2(p%(n+2),(p/(n+2))%(n+2));
    uint face = p/((n+2)*(n+2));
    float3 dir = CubeDirection(face,(float2(xy)-0.5)*(2.0/n)-1);
    uint2 dst = uint2(face*(n+2),1+2*(edge-n)+2*mip)+xy;
    float3 color = Radiance(dir);
    [branch] if (mip > 0) color = Filter(dir,mip/log2(float(edge)));
    Result[dst] = float4(min(color,65000.0),1);
}
