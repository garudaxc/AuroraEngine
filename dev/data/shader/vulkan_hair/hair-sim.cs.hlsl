#include "hair-common.hlsli"

// Four guide chains per group. Positions are displacements in head space,
// so the authored, gravity-loaded groom is an exact equilibrium at rest.
StructuredBuffer<float4> Rest : register(t0);
StructuredBuffer<uint> Neighbour : register(t1);
StructuredBuffer<GuideState> Last : register(t2);
RWStructuredBuffer<GuideState> Next : register(u0);
groupshared float3 D[64];
groupshared float3 BindEdge[64];

float3 Limit(float3 x, float r)
{
    return x * min(1.0, r * rsqrt(max(dot(x,x),1e-16)));
}

void Contact(inout float3 p, float3 rest, float3 c, float3 radii)
{
    float3 q = (p-c)/radii;
    // Some bind points are already against or inside a coarse proxy. Preserve
    // their original clearance, rather than inflating the entire haircut.
    float limit = min(1.0, length((rest-c)/radii));
    float d = length(q);
    p += (p-c) * max(0.0, limit/max(d,1e-5)-1.0);
}

float3 Collide(float3 p, float3 rest)
{
    Contact(p,rest,float3(0,-.013,1.287),float3(.078,.093,.091));
    Contact(p,rest,float3(0,.022,1.244),float3(.068,.065,.077));
    Contact(p,rest,float3(0,-.033,1.227),float3(.078,.071,.092));
    float3 w = ToWorld(p);
    Contact(w,rest,float3(0,-.014,1.126),float3(.057,.060,.100));
    Contact(w,rest,float3(-.119,-.041,1.058),float3(.108,.066,.089));
    Contact(w,rest,float3( .119,-.041,1.058),float3(.108,.066,.089));
    Contact(w,rest,float3(0,-.037,1.045),float3(.167,.081,.081));
    return p + LocalVector(w-ToWorld(p));
}

[numthreads(64,1,1)]
void Main(uint id : SV_DispatchThreadID, uint l : SV_GroupIndex)
{
    // CPU dispatches a multiple of four whole guides. Every lane reaches
    // every barrier, independent of subgroup width and contact state.
    uint j = id & 15;
    uint prev = id - (j>0 ? 1 : 0);
    uint next = id + (j<15 ? 1 : 0);
    float4 bind = Rest[id];
    float3 r = bind.xyz;
    float3 edge = r - Rest[prev].xyz;
    BindEdge[l] = edge;
    float len = length(edge);
    float u = j / 15.0;
    bool fringe = bind.w == 1;
    float free = fringe ? smoothstep(.3,1,u)*.37 :
                 smoothstep(.18,.90,u) * (1.0-smoothstep(1.20,1.32,r.z));
    float3 d = 0, velocity = 0, clump = 0;
    if (Phase == 0)
    {
        GuideState s = Last[id];
        d = s.offset.xyz;
        velocity = d - s.previous.xyz;
        // Couple both sides symmetrically. The last neighbour in each
        // section points back, so no momentum crosses the part or fringe.
        uint g = id/16;
        uint left = (g > 0 && Neighbour[max(g,1u)-1] == g) ? g-1 : g;
        uint right = max(g,Neighbour[g]);
        GuideState a = Last[16*left+j], b = Last[16*right+j];
        float3 mean = .5*(a.offset.xyz+b.offset.xyz);
        float3 meanV = mean-.5*(a.previous.xyz+b.previous.xyz);
        clump = (mean-d)*.032 + (meanV-velocity)*.09;
    }

    // Verlet at 120 Hz. Accel columns already contain dt^2 * acceleration
    // of a rigidly attached point. Subtract the gravity in the bind pose.
    float4 p = float4(r+d,1);
    float3 accel = float3(dot(AccelX,p),dot(AccelY,p),dot(AccelZ,p));
    float gust = Wind * (7.6 + 2.3*sin(43*r.y+22*r.x+13*r.z));
    float3 external = (LocalVector(float3(gust,0,-9.81))+float3(0,0,9.81))/14400;
    float3 inertia = Limit(-LocalVector(accel), .0032);
    float stiffness = lerp(.29,.013, sqrt(free));
    float drag = lerp(.71,.939,free) - .065*(1-smoothstep(0,.00065,length(velocity)));
    float3 candidate = d + velocity*drag + clump + (external+inertia)*free;
    // Soft attachment to the bind shape with stiffer roots and short bangs.
    D[l] = j < 2 ? 0 : Limit(candidate*(1-stiffness),.002 + .072*free);
    GroupMemoryBarrierWithGroupSync();

    float stretchLambda = 0;
    float3 bendLambda = 0;
    // XPBD: per-substep multipliers, scaled compliance alpha = compliance/dt^2.
    // Three disjoint colours for curvature stencils and two for distance edges.
    [loop] for (uint iteration=0; iteration<10; ++iteration)
    {
        [unroll] for (uint colour=0; colour<3; ++colour)
        {
            if (j>=2 && j<15 && j%3==colour)
            {
                float w = j>2 ? 1.0 : 0.0;
                float3 C = D[l]-.5*(D[l-1]+D[l+1]);
                float alpha = lerp(.22,.65,free);
                float3 dl = (-C-alpha*bendLambda)/(1.25+.25*w+alpha);
                bendLambda += dl;
                if (j>2) D[l-1] -= .5*dl;
                D[l] += dl;
                D[l+1] -= .5*dl;
            }
            GroupMemoryBarrierWithGroupSync();
        }

        [unroll] for (uint parity=0; parity<2; ++parity)
        {
            if (j>=2 && (j&1)==parity)
            {
                float w = j>2 ? 1.0 : 0.0;
                float3 v = edge + (D[l]-D[l-1]);
                float lenNow = max(1e-7,length(v));
                const float alpha = .0002;
                float dl = (len-lenNow-alpha*stretchLambda)/(1+w+alpha);
                stretchLambda += dl;
                float3 correction = v*(dl/lenNow);
                if (j>2) D[l-1] -= correction;
                D[l] += correction;
            }
            GroupMemoryBarrierWithGroupSync();
        }
        if (j>=2 && iteration%2==1)
        {
            float3 q = r + D[l];
            D[l] += Collide(q,r) - q;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    // An anchored forward sweep removes residual length error after a fast
    // reversal. Each active lane traverses just its own chain in shared memory.
    float3 solvedVelocity = D[l]-d;
    GroupMemoryBarrierWithGroupSync();
    if (j == 0)
    {
        float3 parent = 0;
        [unroll] for (uint k=2; k<16; ++k)
        {
            float3 e = BindEdge[l+k];
            float3 v = e + (D[l+k]-parent);
            parent += v * sqrt(dot(e,e)/max(dot(v,v),1e-14)) - e;
            D[l+k] = parent;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    float3 offset = D[l];
    float3 span = Rest[next].xyz - Rest[prev].xyz;
    float3 change = D[l+(next-id)]-D[l-(id-prev)];
    float3 a = normalize(span);
    float3 b = normalize(span+change);
    // Shortest arc transports each render fibre's radial offset and normal.
    GuideState result;
    result.rotation = normalize(float4(cross(a,b),max(.001,1+dot(a,b))));
    result.derivative = float4(change * ((j==0 || j==15) ? 1.0 : .5),0);
    result.offset = float4(offset,0);
    // Keep the geometric length clean-up out of the velocity history.
    result.previous = float4(offset-Limit(solvedVelocity,.011),0);
    Next[id] = result;
}
