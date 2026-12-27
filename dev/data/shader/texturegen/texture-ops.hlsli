// One dispatch per graph operation. Input slots are bound even when unused.
// Layout and operation numbers are shared with TextureGraph.cpp.
cbuffer ComputeParams : register(b0)
{
    uint2 Size;
    uint Op;
    uint Seed;
    uint Tileable;
    uint Stops;
    uint Mode;
    uint HasMask;
    float4 P;
    float4 Color0;
    float4 Color1;
    float4 Color2;
    float4 Color3;
    uint2 DispatchOffset;
    uint2 Reserved;
};
Texture2D<float4> A : register(t0);
Texture2D<float4> B : register(t1);
Texture2D<float4> Mask : register(t2);
SamplerState Filter : register(s0);

// Wrap cell identities, not local coordinates. Adjacent tiles share corner values.
float Random(int2 cell, int2 period, uint salt)
{
    if (Tileable != 0)
        // Neighbor stencils reach at most one cell below zero. Shift first
        // so both shader compilers use an unsigned remainder.
        cell = int2(uint2(cell + period) % uint2(period));
    uint h = asuint(cell.x) * 0x85ebca6bu ^ asuint(cell.y) * 0xc2b2ae35u ^ Seed ^ salt;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return (h >> 8) * (1.0 / 16777216.0);
}

float ValueNoise(float2 uv, int period, uint salt)
{
    float2 p = uv * period;
    int2 c = int2(floor(p));
    float2 w = frac(p);
    w = w*w*(3.0-2.0*w);
    return lerp(lerp(Random(c,period,salt), Random(c+int2(1,0),period,salt), w.x),
                lerp(Random(c+int2(0,1),period,salt), Random(c+1,period,salt), w.x), w.y);
}

float Fractal(float2 uv)
{
    float sum = 0, weight = 1, total = 0;
    int frequency = int(P.x);
    [loop] for (int i = 0; i < int(P.y); ++i)
    {
        sum += weight * ValueNoise(uv, frequency, 101u + i);
        total += weight;
        frequency *= 2;
        weight *= P.z;
    }
    return sum / total;
}

// Nearest feature point, cell boundary, or jittered stars / scratches.
float Cells(float2 uv, bool scatter)
{
    int period = int(P.x);
    float2 p = uv * period;
    int2 c = int2(floor(p));
    float nearest = 10, second = 10, light = 0;
    float2 dir = float2(cos(P.w), sin(P.w));
    [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int x = -1; x <= 1; ++x)
    {
        int2 offset = int2(x,y);
        int2 cell = c + offset;
        float2 jitter = float2(Random(cell,period,7), Random(cell,period,37));
        float2 d = offset + 0.5 + (jitter - 0.5) * (scatter ? 1.0 : P.y) - frac(p);
        if (scatter)
        {
            float2 local = float2(dot(d,dir), dot(d,float2(-dir.y,dir.x)));
            local.x /= P.z;
            float brightness = Random(cell,period,71);
            light = max(light, (1.0 - smoothstep(0.0,P.y,length(local))) * brightness * brightness);
        }
        else
        {
            float dist = dot(d,d);
            second = min(second, max(nearest,dist));
            nearest = min(nearest,dist);
        }
    }
    if (scatter) return light;
    return Mode == 0 ? saturate(sqrt(nearest)) : saturate(sqrt(second)-sqrt(nearest));
}

float Bricks(float2 uv)
{
    int2 cells = int2(P.xy);
    float2 p = uv * cells;
    p.x += (int(floor(p.y)) & 1) * P.w;
    float2 edge = (0.5-abs(frac(p)-0.5)) * (max(P.x,P.y)/P.xy);
    float gap = min(edge.x,edge.y);
    float shade = Random(int2(floor(p)),cells,11);
    return (0.55+0.45*shade) * smoothstep(P.z, P.z+0.04, gap);
}

float4 Ramp(float v)
{
    float t = saturate(v) * (Stops-1);
    if (t < 1) return lerp(Color0,Color1,t);
    if (t < 2) return lerp(Color1,Color2,t-1);
    return lerp(Color2,Color3,t-2);
}

float4 Gray(float v) { return float4(v,v,v,1); }

float4 ReadA(float2 uv)
{
    float4 src = A.SampleLevel(Filter,uv,0);
    return (HasMask & 2) ? Gray(src.r) : src;
}

float4 Evaluate(float2 uv)
{
    switch (Op)
    {
    case 1: return Gray(ValueNoise(uv,int(P.x),101));
    case 2: return Gray(Fractal(uv));
    case 3: return Gray(Cells(uv,false));
    case 4: return Gray((Mode == 0 ? uv.x : uv.y)*P.x);
    case 5: return Gray(0.5+0.5*cos(6.2831853*dot(uv,P.xy)));
    case 6: return Gray(Bricks(uv));
    case 7:
    {
        float2 d = abs(uv-0.5);
        float r = Mode == 0 ? length(d) : (Mode == 1 ? d.x : max(d.x,d.y));
        return Gray(1.0-smoothstep(0.0,P.y,abs(r-P.x)));
    }
    case 8: return Gray(Cells(uv,true));
    case 9:
    {
        float displacement = B.SampleLevel(Filter,uv,0).r - 0.5;
        return ReadA(uv+displacement*P.xy);
    }
    case 10: return ReadA(uv*P.xy + P.zw);
    case 11:
    {
        float4 src = ReadA(uv);
        return float4(pow(saturate((src.rgb-P.x)/(P.y-P.x)),P.z),src.a);
    }
    case 12: return Ramp(ReadA(uv).r);
    case 13:
    {
        float4 src = ReadA(uv);
        return float4(1.0-src.rgb,src.a);
    }
    case 14:
    {
        float4 base = ReadA(uv);
        float4 layer = B.SampleLevel(Filter,uv,0);
        if ((HasMask & 4) != 0) layer = Gray(layer.r);
        float alpha = P.x;
        if ((HasMask & 1) != 0) alpha *= saturate(Mask.SampleLevel(Filter,uv,0).r);
        if (Mode == 1) layer = float4(base.rgb+layer.rgb,base.a);
        if (Mode == 2) layer = float4(base.rgb*layer.rgb,base.a);
        return lerp(base,layer,alpha);
    }
    case 15: return Gray(ReadA(uv)[Mode]);
    case 16:
    {
        float2 texel = 1.0 / float2(Size);
        float tl = A.SampleLevel(Filter, uv + float2(-texel.x, -texel.y), 0).r;
        float t  = A.SampleLevel(Filter, uv + float2( 0.0,     -texel.y), 0).r;
        float tr = A.SampleLevel(Filter, uv + float2( texel.x, -texel.y), 0).r;
        float l  = A.SampleLevel(Filter, uv + float2(-texel.x,  0.0),     0).r;
        float r  = A.SampleLevel(Filter, uv + float2( texel.x,  0.0),     0).r;
        float bl = A.SampleLevel(Filter, uv + float2(-texel.x,  texel.y), 0).r;
        float b  = A.SampleLevel(Filter, uv + float2( 0.0,      texel.y), 0).r;
        float br = A.SampleLevel(Filter, uv + float2( texel.x,  texel.y), 0).r;
        float ds = (tr + 2.0 * r + br) - (tl + 2.0 * l + bl);
        float dt = (bl + 2.0 * b + br) - (tl + 2.0 * t + tr);
        // Aurora forward-pbr 使用 TextureUv(uv) = (u, 1-v)，纹理 +t 对应模型 -v。
        // 因此切线空间法线 (-dh/du, -dh/dv, 1) = (-ds, +dt, 1)；flip_y 用于导出 glTF 约定。
        float ny = (P.y > 0.5 ? -dt : dt) * (P.z > 0 ? P.z : P.x);
        float3 n = normalize(float3(-ds * P.x, ny, 1.0));
        if (Mode != 0)
            n = n * 0.5 + 0.5;
        return float4(n, 1.0);
    }
    case 17: return Color0;
    case 18: return Gray(lerp(P.x,P.y,ReadA(uv).r));
    default: return ReadA(uv);
    }
}
