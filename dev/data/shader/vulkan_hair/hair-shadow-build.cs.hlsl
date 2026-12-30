#include "hair-common.hlsli"

StructuredBuffer<float4> InputPoints : register(t0);
// Front depth followed by four planes of fixed-point optical thickness.
RWStructuredBuffer<uint> Scratch : register(u0);
[[vk::image_format("r32f")]]
RWTexture2D<float> Front : register(u1);
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> Transmit : register(u2);

// A projected segment touches each pixel at most once. With at most eight
// stops per contribution and the exact number of represented strands as its
// weight, even the sum of all four planes fits in a uint.
float FixedScale()
{
    return float(min(4096u, 0x1fffffffu / PointCount));
}

uint HashGroup(uint i)
{
    i += 0x9e3779b9u;
    i = (i ^ (i >> 16)) * 0x7feb352du;
    i = (i ^ (i >> 15)) * 0x846ca68bu;
    return i ^ (i >> 16);
}

// Mean signed area under an edge across a clipped pixel column. The edge
// sweeps 'span' pixels vertically, with its midpoint d above the pixel centre.
// Subtract the two edge integrals to include the taper at strand tips.
float EdgeIntegral(float d, float span)
{
    float major = max(1.0, span);
    float minor = min(1.0, span);
    float u = abs(d);
    float corner = max(0.0, 0.5*(major+minor)-u);
    float area = u <= 0.5*(major-minor) ? u/major
        : 0.5 - corner*corner/max(2.0*span, 1e-9);
    return sign(d)*area;
}

void ProjectSegment(uint id)
{
    // Stratify whole fibres, including the partial final group. Fixed strides
    // would alias the groom's periodic fringe and left/right distribution.
    uint group = id / Stride;
    uint knot = id % Stride;
    uint firstStrand = group * ShadowStep;
    uint strands = PointCount / Stride;
    if (firstStrand >= strands || knot+1 >= Stride) return;
    uint weight = min(ShadowStep, strands-firstStrand);
    uint strand = firstStrand + HashGroup(group) % weight;
    uint i = 2*(strand*Stride+knot);
    float4 a = InputPoints[i], b = InputPoints[i+2];
    float4 p = float4(ToWorld(a.xyz),1), q = float4(ToWorld(b.xyz),1);
    float2 depth = float2(dot(p,ClipW),dot(q,ClipW));
    if (min(depth.x,depth.y) <= 0.0001) return;
    float2 invZ = rcp(depth);
    float2 size = float2(Width,Height);
    float2 axis = float2(0.5,-0.5)*size;
    float2 A = 0.5*size + axis*float2(dot(p,ClipX),dot(p,ClipY))*invZ.x;
    float2 B = 0.5*size + axis*float2(dot(q,ClipX),dot(q,ClipY))*invZ.y;
    bool flip = abs(B.y-A.y) > abs(B.x-A.x);
    if (flip) { A = A.yx; B = B.yx; size = size.yx; }
    float2 delta = B-A;
    if (abs(delta.x) < 1e-5) return;
    float slope = delta.y/delta.x;
    float focal = 0.5*Width*length(ClipX.xyz);
    float2 radii = float2(a.w,b.w)*invZ*(WidthScale*focal*sqrt(1+slope*slope));
    float left = max(0.0,min(A.x,B.x));
    float right = min(size.x,max(A.x,B.x));
    if (right <= left) return;
    float scale = FixedScale()*weight;
    // Silhouettes too thin to add even half a fixed-point unit must not
    // move the front depth ahead of other strands in the same texel.
    float minCoverage = max(0.0002, 1.0-exp2(-0.5/scale));
    int last = int(ceil(right));
    [loop] for (int x = int(left); x < last; ++x)
    {
        float2 limits = float2(max(left,float(x)),min(right,float(x+1)));
        float2 t = saturate((limits - A.x)/delta.x);
        float2 center = A.y + delta.y*t;
        float2 width = lerp(radii.xx,radii.yy,t);
        float2 lower = center-width, upper = center+width;
        float low = max(0.0,min(lower.x,lower.y));
        float high = min(size.y,max(upper.x,upper.y));
        if (high <= low) continue;
        float z = rcp(lerp(invZ.x,invZ.y,0.5*(t.x+t.y)));
        int end = int(ceil(high));
        [loop] for (int y = int(low); y < end; ++y)
        {
            float top = EdgeIntegral(0.5*(upper.x+upper.y)-y-0.5, abs(upper.x-upper.y));
            float bottom = EdgeIntegral(0.5*(lower.x+lower.y)-y-0.5, abs(lower.x-lower.y));
            float cov = (limits.y-limits.x)*(top-bottom);
            if (cov < minCoverage) continue;
            uint pixel = flip ? x*Width+y : y*Width+x;
            if (Phase == 1)
            {
                InterlockedMin(Scratch[pixel],asuint(z));
            }
            else
            {
                float dz = z-asfloat(Scratch[pixel]);
                uint layer = dz < 0.003 ? 1 : dz < 0.012 ? 2 : dz < 0.040 ? 3 : 4;
                float stops = -log2(max(1.0/256.0,1.0-cov));
                uint amount = uint(stops*scale+0.5);
                InterlockedAdd(Scratch[layer*Width*Height+pixel],amount);
            }
        }
    }
}

[numthreads(128,1,1)]
void Main(uint id : SV_DispatchThreadID)
{
    uint pixels = Width*Height;
    if (Phase == 1 || Phase == 2)
    {
        ProjectSegment(id);
        return;
    }
    if (id >= pixels) return;
    if (Phase == 0)
    {
        Scratch[id] = asuint(1e6);
        [unroll] for (uint k = 1; k <= 4; ++k) Scratch[k*pixels+id] = 0;
        return;
    }

    // The last depth knot (160 mm) includes the tail of the entire groom.
    uint2 xy = uint2(id%Width,id/Width);
    uint4 sum;
    sum.x = Scratch[pixels+id];
    sum.y = sum.x + Scratch[2*pixels+id];
    sum.z = sum.y + Scratch[3*pixels+id];
    sum.w = sum.z + Scratch[4*pixels+id];
    Front[xy] = asfloat(Scratch[id]);
    Transmit[xy] = exp2(float4(sum)*(-ShadowDensity/FixedScale()));
}
