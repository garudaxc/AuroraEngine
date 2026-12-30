#include "hair-common.hlsli"
#include "hair-shadow.hlsli"

StructuredBuffer<float4> InputPoints : register(t0);
Texture2D<float> Front0 : register(t1);
Texture2D<float4> Transmission0 : register(t2);
Texture2D<float> Front1 : register(t3);
Texture2D<float4> Transmission1 : register(t4);
RWStructuredBuffer<float4> OutputPoints : register(u0);

[numthreads(128,1,1)]
void Upload(uint i : SV_DispatchThreadID)
{
    if (i >= PointCount) return;
    OutputPoints[2*i] = InputPoints[2*i];
    OutputPoints[2*i+1] = InputPoints[2*i+1];
}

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

// Evaluate the same spotlight cone, colour and distance falloff used on skin.
// Compress radiance for the portrait model and keep the glossy surface lobe
// less attenuated than light scattered inside the fibre bundle.
float3 Spot(HairLamp lamp, Texture2D<float> front, Texture2D<float4> transmission,
            float4 p, float3 T, float3 N, float3 V, float3 pigment, float shift, float tone, float sheen)
{
    if (lamp.positionInvRange.w == 0) return 0;
    float3 delta = lamp.positionInvRange.xyz - p.xyz;
    float distance = max(length(delta),.001);
    float3 L = delta / distance;
    float cone = smoothstep(lamp.axisOuter.w, max(lamp.colorInner.w,lamp.axisOuter.w+.0001), dot(L,lamp.axisOuter.xyz));
    float fade = saturate(1.0 - pow(distance*lamp.positionInvRange.w,4.0));
    if (cone*fade <= 0) return 0;
    float3 flux = lamp.colorInner.rgb * (cone*fade*fade/(distance*distance));
    float3 power = flux / (12.0 + max(flux.r,max(flux.g,flux.b)));
    float3 clip = float3(dot(lamp.clipX,p),dot(lamp.clipY,p),dot(lamp.clipW,p));
    float visibility = lerp(1.0,HairVisibility(front,transmission,clip,lamp.params,true),lamp.params.w);
    float3 scatter = pigment * tone * saturate(.38+.74*dot(N,L));
    float3 glint = Reflection(T,N,V,L,pigment,shift) * (Gloss*sheen);
    return power * (scatter*visibility + glint*sqrt(visibility));
}

float3 Shade(float4 world, float3 T, float3 N, float3 V, float tone, uint strand, float u)
{
    // Low-frequency studio environment and bounce remain independent of the
    // two local lamps, including when the lamps are shadowed or switched off.
    float3 sky = normalize(float3(.72,.62,.94));
    float3 side = normalize(float3(-.85,.50,.48));
    float warm = Noise(strand);
    float shift = (Noise(strand+571)-.5)*.16;
    float3 pigment = lerp(float3(.36,.144,.087),float3(1.02,.53,.296),warm);
    float diffuse = .21 + .70 * saturate(.50 + .60*dot(N,sky)) + .20*saturate(dot(N,side));
    float edge = 1.0-saturate(dot(N,V));
    float lower = smoothstep(.18,.67,u);
    float bounce = saturate(.28-.7*N.y+.19*abs(N.x));
    float3 base = pigment * (diffuse * (.82+.36*u) + lower*bounce*.80);
    base += .68*edge*edge*saturate(dot(N,side)) * float3(.50,.52,.62);
    float3 spec = Reflection(T,N,V,sky,pigment,shift)
                + .56 * Reflection(T,N,V,side,pigment,shift) * float3(.88,.92,1);
    float sheen = sqrt(tone) * lerp(.55,1.45,Noise(strand+103));
    float3 c = base*tone + Gloss*sheen*spec;
    HairLamp key = { LampX0, LampY0, LampW0, LampParams0, PositionRange0, AxisOuter0, ColorInner0 };
    HairLamp rim = { LampX1, LampY1, LampW1, LampParams1, PositionRange1, AxisOuter1, ColorInner1 };
    c += Spot(key,Front0,Transmission0,world,T,N,V,pigment,shift,tone,sheen);
    c += Spot(rim,Front1,Transmission1,world,T,N,V,pigment,shift,tone,sheen);
    return c * Brightness;
}

[numthreads(128,1,1)]
void Main(uint i : SV_DispatchThreadID)
{
    if (i >= PointCount) return;
    float4 pos = InputPoints[2*i];
    float4 normal = InputPoints[2*i+1];
    float4 q = float4(ToWorld(pos.xyz),1);
    float z = dot(ClipW,q);
    float2 xy = float2(dot(ClipX,q),-dot(ClipY,q)) / max(z,Eye.w);
    xy = (0.5 + 0.5*xy) * float2(Width,Height);
    uint j = i % Stride;
    float3 before = InputPoints[2*(i - (j > 0 ? 1 : 0))].xyz;
    float3 after = InputPoints[2*(i + (j+1 < Stride ? 1 : 0))].xyz;
    float3x3 R = float3x3(HeadX.xyz,HeadY.xyz,HeadZ.xyz);
    float3 T = normalize(mul(R,after-before));
    float3 c = DebugMode == 4 ? normal.xyz :
        Shade(q,T,mul(R,normal.xyz),normalize(Eye.xyz-q.xyz),normal.w,i/Stride,float(j)/(Stride-1));
    uint3 rgb = uint3(sqrt(saturate(c / 12.0)) * 255 + .5);
    uint radius = min(255u, uint(64 * WidthScale * Focal * pos.w / max(z,Eye.w) + 0.5));
    OutputPoints[i] = float4(xy,z,asfloat(rgb.x | (rgb.y << 8) | (rgb.z << 16) | (radius << 24)));
}
