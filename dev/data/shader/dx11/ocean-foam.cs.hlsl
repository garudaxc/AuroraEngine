// Active breakers and transported residue share a snapped, world-space window.
// The coordinate is the wave's parametric XY before horizontal displacement.
cbuffer ComputeParams : register(b0)
{
    float2 Center;
    float2 OldCenter;
    float2 Wind;
    float Dt;
    float Strength;
    float Amount;
    float Side;
    float WaveSide;
    float Keep;
    float InvHeight;
    float Lifetime;
    float DriftSpeed;
    float Extent;
};
Texture2D<float4> LongField : register(t0);
Texture2D<float4> WindField : register(t1);
Texture2D<float4> FineSurface : register(t2);
Texture2D<float4> Previous : register(t3);
SamplerState Periodic : register(s0);
SamplerState BorderClamp : register(s1);
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> Result : register(u0);

// Differentiate each band at its own sample spacing. Differencing the
// interpolated long band at sub-texel distances would make curvature spike
// along the 6 m grid lines. Combine gradients before taking the determinant.
struct WaveBand
{
    float height;
    float bend;
    float3 dx;
    float3 dy;
};

WaveBand EvaluateBand(Texture2D<float4> field, float2 p, float period)
{
    float h = period/WaveSide;
    float2 uv = p/period + 0.5/WaveSide;
    float2 stepUV = float2(1.0/WaveSide,0.0);
    float3 east = field.SampleLevel(Periodic,uv+stepUV,0).xyz;
    float3 west = field.SampleLevel(Periodic,uv-stepUV,0).xyz;
    float3 north = field.SampleLevel(Periodic,uv+stepUV.yx,0).xyz;
    float3 south = field.SampleLevel(Periodic,uv-stepUV.yx,0).xyz;
    WaveBand band;
    band.height = field.SampleLevel(Periodic,uv,0).z;
    band.bend = (4.0*band.height-east.z-west.z-north.z-south.z)/h;
    band.dx = (east-west)/(2.0*h);
    band.dy = (north-south)/(2.0*h);
    return band;
}

[numthreads(8,8,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    uint2 q = id.xy;
    float2 p = Center + ((float2(q)+0.5)/Side-0.5)*Extent;
    float2 oldUV = (p-OldCenter)/Extent+0.5;
    bool valid = Keep > 0.5 && all(abs(oldUV-0.5)<0.5);
    if (Amount<=0)
    {
        Result[q] = 0;
        return;
    }
    if (Dt==0 && valid)
    {
        // A camera-only shift has integral texel offsets. Avoid filtering twice.
        Result[q] = Previous.Load(int3(int2(oldUV*Side),0));
        return;
    }
    WaveBand swell = EvaluateBand(LongField,p,1536.0);
    WaveBand wave = EvaluateBand(WindField,p,211.0);
    float3 dx = swell.dx+wave.dx;
    float3 dy = swell.dy+wave.dy;
    float2 slope = float2(dx.z,dy.z);
    float shear = 0.5*(dx.y+dy.x);
    float trace = 0.5*(dx.x+dy.y);
    float principal = length(float2(0.5*(dx.x-dy.y),shear))-trace;
    float compression = 1.0-((1.0+dx.x)*(1.0+dy.y)-dx.y*dy.x);
    float pressure = 0.60*principal + 0.40*compression;

    // Orient the short axis of the ridge toward propagation. Use wind only
    // to choose the sign, including for crossing waves.
    float2 axis = float2(-shear,dx.x+principal);
    if (dot(axis,axis)<1e-8) axis = float2(dy.y+principal,-shear);
    axis = dot(axis,axis)>1e-8 ? normalize(axis) : Wind;
    if (dot(axis,Wind)<0) axis = -axis;
    float forwardSlope = dot(slope,axis);
    float bend = wave.bend+0.36*swell.bend;
    float relativeHeight = (wave.height+0.24*swell.height)*InvHeight;
    float high = smoothstep(-0.2,0.94,relativeHeight);
    float ridge = smoothstep(0.012,0.112,bend);
    float face = (1.0-smoothstep(0.005,0.117,forwardSlope))
               * (1.0-smoothstep(0.14,0.30,-forwardSlope));
    // Capillary-scale roughness modulates a breaking front but cannot start
    // identical white flecks on every repetition of the 29 m domain.
    float chop = 0;
    if (WaveSide>128)
        chop = saturate(length(FineSurface.SampleLevel(Periodic,p/29.0+0.5/WaveSide,0).xy)*3.8);
    float onset = 0.275-0.021*Strength;
    float source = smoothstep(onset,onset+0.168,pressure+0.028*chop);
    source = saturate(source*ridge*face*high*Amount*(1.03+0.17*chop));

    // The displaced mesh already carries the wave's orbital motion. Only
    // backtrace relative drift here, including the local downhill slip and
    // shear along a breaking front. Reject taps beyond the old world window.
    float2 velocity = DriftSpeed*Wind - 1.48*slope + 0.44*Strength*pressure*axis;
    velocity /= max(1.0,length(velocity)/1.55);
    float2 uv = oldUV-velocity*(Dt/Extent);
    float4 old = 0;
    if (valid && all(abs(uv-0.5)<0.5))
        old = Previous.SampleLevel(BorderClamp,uv,0);

    // A short-lived crest sheds into a separately conserved residual layer.
    // Both response rates are in seconds and independent of display cadence.
    float attack = 1.0-exp(-Dt/0.043);
    float crown = valid ? lerp(old.x,source,source>old.x ? attack : 1.0-exp(-Dt/0.082)) : source;
    float residue = old.y*exp(-Dt/Lifetime);
    float shed = (old.x+crown)*0.5;
    residue += (1.0-residue)*(1.0-exp(-Dt*shed*3.5));
    // Carry a short-lived offset for the bubbles' material coordinates.
    // Incoming fresh water renews the mapping and prevents unbounded stretch.
    float2 offset = (old.zw+velocity*Dt)*exp(-Dt*(0.48+2.1*crown));
    Result[q] = float4(saturate(crown),saturate(residue),offset);
}
