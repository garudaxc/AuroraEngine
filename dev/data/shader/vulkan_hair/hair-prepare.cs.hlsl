#include "hair-common.hlsli"

StructuredBuffer<float4> InputPoints : register(t0);
RWStructuredBuffer<float4> OutputPoints : register(u0);

float Noise(uint i)
{
    i = (i ^ (i >> 16)) * 0x7feb352du;
    i = (i ^ (i >> 15)) * 0x846ca68bu;
    return float(i ^ (i >> 16)) * (1.0 / 4294967296.0);
}

// Longitudinal fibre reflection. A broad pigment-coloured lobe sits
// below a cooler, tighter cuticle glint. Offset both per strand so nearby
// fibres don't light up as a single uninterrupted white band.
float3 Reflection(float3 T, float3 N, float3 V, float3 L, float3 pigment, float shift)
{
    float3 B = V + L;
    float3 H = B * rsqrt(max(dot(B,B),1e-6));
    float h = dot(T,H) + shift;
    float facing = saturate(.15 + .85*dot(N,H));
    float angular = facing*facing;
    float visibility = angular * facing * saturate(.26 + .9*dot(N,L));
    float cuticle = exp2(-74.0*(h+.072)*(h+.072));
    float scatter = exp2(-22.0*(h-.115)*(h-.115));
    return visibility * (float3(3.75,3.24,2.93) * cuticle + 3.55 * pigment * scatter);
}

float3 Shade(float3 T, float3 N, float3 V, float tone, uint strand, float u)
{
    float3 key = normalize(float3(.72,.62,.94));
    float3 rim = normalize(float3(-.65,-.81,.52));
    float3 fill = normalize(float3(-.85,.50,.48));
    float warm = Noise(strand);
    float shift = (Noise(strand+571)-.5)*.16;
    float3 pigment = lerp(float3(.36,.144,.087),float3(1.02,.53,.296),warm);
    float diffuse = .23 + .97 * saturate(.58 + .57*dot(N,key))
                         + .31 * saturate(dot(N,fill)) + .38 * saturate(dot(N,rim));
    float edge = 1.0-saturate(dot(N,V));
    float lower = smoothstep(.18,.67,u);
    float bounce = saturate(.28-.7*N.y+.19*abs(N.x));
    float3 base = pigment * (diffuse * (.82+.36*u) + lower*bounce*1.36);
    base += saturate(dot(N,rim))*edge*.78 * float3(.98,.74,.60);
    base += .9*edge*edge*saturate(dot(N,fill)) * float3(.50,.52,.62);

    float3 spec = Reflection(T,N,V,key,pigment,shift)
                + .56 * Reflection(T,N,V,fill,pigment,shift) * float3(.88,.92,1)
                + 1.02 * Reflection(T,N,V,rim,pigment,shift) * float3(1,.92,.83);
    // Light reflected at the surface travels less through the bulk hair.
    // Retain some occlusion at the dark roots and vary the sheen per fibre.
    float sheen = sqrt(tone) * lerp(.55,1.45,Noise(strand+103));
    return (base*tone + Gloss*sheen*spec) * Brightness;
}

[numthreads(128,1,1)]
void Main(uint i : SV_DispatchThreadID)
{
    if (i >= PointCount) return;
    float4 pos = InputPoints[2*i];
    float4 normal = InputPoints[2*i+1];
    if (Phase != 0)
    {
        normal.w *= 0.34 + 1.23*Softbox(pos.xyz);
        OutputPoints[2*i] = pos;
        OutputPoints[2*i+1] = normal;
        return;
    }
    float4 q = float4(ToWorld(pos.xyz),1);
    float z = dot(ClipW,q);
    float2 xy = float2(dot(ClipX,q),-dot(ClipY,q)) / max(z,Eye.w);
    xy = (0.5 + 0.5*xy) * float2(Width,Height);
    uint j = i % Stride;
    float3 before = InputPoints[2*(i - (j > 0 ? 1 : 0))].xyz;
    float3 after = InputPoints[2*(i + (j+1 < Stride ? 1 : 0))].xyz;
    float3x3 R = float3x3(HeadX.xyz,HeadY.xyz,HeadZ.xyz);
    float3 T = normalize(mul(R,after-before));
    float3 c = Shade(T,mul(R,normal.xyz),normalize(Eye.xyz-q.xyz),normal.w,i/Stride,float(j)/(Stride-1));
    if (DebugMode == 4) c = normal.xyz;
    uint3 rgb = uint3(sqrt(saturate(c / 12.0)) * 255 + .5);
    uint radius = min(255u, uint(64 * WidthScale * Focal * pos.w / max(z,Eye.w) + 0.5));
    OutputPoints[i] = float4(xy,z,asfloat(rgb.x | (rgb.y << 8) | (rgb.z << 16) | (radius << 24)));
}
