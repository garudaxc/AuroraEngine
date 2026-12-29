#include "hair-common.hlsli"

StructuredBuffer<float4> Projected : register(t0);
StructuredBuffer<uint4> Tiles : register(t1);
Texture2D<float> SceneDepth : register(t2);
StructuredBuffer<uint> References : register(t3);
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> Layer : register(u0);

// One workgroup owns a tile. No global atomics for colour or coverage.
// Fixed point makes the result independent of reference insertion order.
static const uint Slices = 12;
// The first 11 mm behind the front surface get half the slices. The last
// slice gathers the tail beyond 121 mm, independent of the tile's far end.
static const float HalfRangeMetres = 0.011;
groupshared uint4 Accum[Slices * 64];
groupshared float ZBuffer[64];
groupshared float Nearest[64];

// A surface crossing near the far side of the head must not move the
// near strand bins. Only interpolate the conservative front bound.
float NearBound(int2 tile)
{
    tile = clamp(tile, int2(0,0), int2(TilesX,TilesY)-1);
    return asfloat(Tiles[1+tile.y*TilesX+tile.x].y);
}

float PixelNear(int2 tile, uint2 pixel)
{
    float2 q = (float2(pixel % 8)+0.5)*0.25-1;
    int2 step = int2(sign(q));
    float a = NearBound(tile);
    float b = min(a,NearBound(tile+int2(step.x,0)));
    float c = min(a,NearBound(tile+int2(0,step.y)));
    float d = min(min(b,c),NearBound(tile+step));
    return lerp(lerp(a,b,abs(q.x)),lerp(c,d,abs(q.x)),abs(q.y));
}

// Integral of a unit square projected onto the cross-strand axis. The
// distribution is trapezoidal, with a rectangular limit for axis-aligned lines.
float Integral(float d, float2 cs)
{
    float u = abs(d);
    float corner = max(0,0.5*(cs.x+cs.y)-u);
    float f = u < 0.5*(cs.x-cs.y) ? u/cs.x : 0.5 - corner*corner/max(2*cs.x*cs.y,1e-9);
    return sign(d)*f;
}

void Splat(uint i, int2 origin)
{
    float4 a = Projected[i], b = Projected[i+1];
    float2 D = b.xy-a.xy;
    bool flip = abs(D.y)>abs(D.x);
    float2 A = (flip ? a.yx-origin.yx : a.xy-origin);
    float2 d = flip ? D.yx : D.xy;
    float2 cs = normalize(abs(d));
    float slope = d.y/d.x;
    float2 radii = float2(Radius(a),Radius(b));
    float3 ca = Radiance(a), cb = Radiance(b);
    float left = A.x+min(d.x,0.0);
    float right = A.x+max(d.x,0.0);
    int first = max(0,int(floor(left)));
    int last = min(7,int(ceil(right))-1);
    for (int x=first; x<=last; ++x)
    {
        float endWeight = saturate(min(x+1.0,right)-max(float(x),left));
        float lineY = A.y + (x+.5-A.x)*slope;
        float t = saturate((x+.5-A.x)/d.x);
        float z = lerp(a.z,b.z,t);
        float r = lerp(radii.x,radii.y,t);
        float extent = (r+0.5*cs.y)/cs.x;
        int low = max(0,int(floor(lineY-extent)));
        int high = min(7,int(floor(lineY+extent)));
        float3 color = lerp(ca,cb,t);
        for (int y=low; y<=high; ++y)
        {
            uint pixel = flip ? x*8+y : y*8+x;
            if (z>ZBuffer[pixel]+0.0001) continue;
            float dist = (y+0.5-lineY)*cs.x;
            float cov = (Integral(dist+r,cs)-Integral(dist-r,cs))*endWeight;
            if (cov < 0.0002) continue;
            float opticalDepth = -log2(max(0.0001,1.0-cov));
            // Spend more bins near the front, where transmittance is highest.
            float dz = max(0, z-Nearest[pixel]);
            uint slice = min(Slices-1,uint(Slices*dz/(dz+HalfRangeMetres)));
            uint slot = slice*64+pixel;
            uint4 q = uint4(float4(color,1)*(4096.0*opticalDepth)+0.5);
            InterlockedAdd(Accum[slot].x,q.x);
            InterlockedAdd(Accum[slot].y,q.y);
            InterlockedAdd(Accum[slot].z,q.z);
            InterlockedAdd(Accum[slot].w,q.w);
        }
    }
}

[numthreads(8,8,1)]
void Main(uint2 tile : SV_GroupID, uint2 pixel : SV_DispatchThreadID, uint lane : SV_GroupIndex)
{
    uint4 info = Tiles[1+tile.y*TilesX+tile.x];
    bool inside = pixel.x<Width && pixel.y<Height;
    float scene = inside ? SceneDepth.Load(int3(pixel,0)) : 0;
    float z = DepthBias/(scene-DepthScale);
    float2 ndc = ((float2(pixel)+.5)/float2(Width,Height)-.5)*float2(2,-2);
    float3 ray = ClipW.xyz + ndc.x*ClipX.xyz/dot(ClipX.xyz,ClipX.xyz)
                            + ndc.y*ClipY.xyz/dot(ClipY.xyz,ClipY.xyz);
    float shadow = DebugMode == 0 ? .36*(1-Softbox(ToLocal(Eye.xyz+ray*z))) : 0;
    if (info.x==0)
    {
        if (inside) Layer[pixel]=float4(0,0,0,shadow);
        return;
    }
    ZBuffer[lane] = z;
    Nearest[lane] = PixelNear(int2(tile),pixel);
    [unroll] for(uint j=0;j<Slices;++j) Accum[j*64+lane]=0;
    GroupMemoryBarrierWithGroupSync();
    uint count = min(info.x,Capacity-min(Capacity,info.w));
    for (uint ref=lane; ref<count; ref+=64)
        Splat(References[info.w+ref],int2(tile*8));
    GroupMemoryBarrierWithGroupSync();

    if (!inside) return;
    float3 C=0;
    float T=1;
    uint first=0;
    for (uint k=0;k<Slices && T>0.003;++k)
    {
        float4 v = float4(Accum[k*64+lane]);
        if (v.w==0) continue;
        if (T==1) first=k;
        // Model occlusion by the fine undercoat in densely occupied pixels.
        float pass = exp2(-v.w/4096.0 * (1.0+0.55*saturate(v.w/6000.0)));
        C += T*(1-pass)*v.rgb/v.w;
        T *= pass;
    }
    if (DebugMode==1) C = 5.0*(1-T);
    if (DebugMode==2)
    {
        float load = saturate(log2(max(1.0,float(info.x)))/11.0);
        C = 3*float3(load*load, 1-abs(2*load-1), 1-load);
        T = 0;
    }
    if (DebugMode==3) C = (1-T)*lerp(float3(.05,2,4),float3(5,.1,.03),float(first)/(Slices-1));
    Layer[pixel] = info.x==count ? float4(C,1-T*(1-shadow)) : float4(12,0,6,1);
}
