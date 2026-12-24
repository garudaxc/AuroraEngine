struct Particle
{
    float3 position;
    uint seed;
    float3 velocity;
    uint generation;
};

cbuffer ComputeParams : register(b0)
{
    uint count, gasCount, seed, initialize;
    float dt, time, gravity, innerRadius;
    float outerRadius, disturbance, drag, thickness;
    float4 gasSizeAndLight;
    float4 dustSizeAndLight;
    float4 gasColorLow, gasColorHigh, dustColorLow, dustColorHigh;
};
StructuredBuffer<Particle> previous : register(t0);
RWStructuredBuffer<Particle> nextState : register(u0);
RWByteAddressBuffer instances : register(u1);

uint Hash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}
float Sample(uint x) { return float(Hash(x) >> 8) * (1.0 / 16777216.0); }

Particle Spawn(uint id, uint generation, bool outside)
{
    Particle p;
    p.seed = Hash(seed ^ Hash(id) ^ Hash(generation));
    p.generation = generation;
    float safeInner = max(innerRadius, 0.05);
    float safeOuter = max(outerRadius, safeInner * 1.3);
    float start = outside ? 0.85 * safeOuter : 1.25 * safeInner;
    float radius = max(sqrt(lerp(start * start, safeOuter * safeOuter, Sample(p.seed))), 0.01);
    float phi = Sample(p.seed + 1) * 6.283185307;
    // Seed the gas in two curved bands with a diffuse background population.
    if (id < gasCount && Sample(p.seed + 7) < 0.72)
    {
        float arm = Sample(p.seed + 8) < 0.5 ? 0.0 : 3.141592654;
        float scatter = (Sample(p.seed + 9) + Sample(p.seed + 10) - 1.0) * 0.64;
        phi = arm + 2.2 * log(max(radius / safeInner, 1e-4)) + scatter + (outside ? time * 0.085 : 0);
    }
    float tilt = (Sample(p.seed + 2) * 2 - 1) * thickness;
    // Right-handed Z-up: disk lies in XY plane, tilted out of plane along Z.
    float3 radial = float3(cos(phi), sin(phi) * cos(tilt), sin(phi) * sin(tilt));
    float3 tangent = float3(-sin(phi), cos(phi) * cos(tilt), cos(phi) * sin(tilt));
    p.position = radius * radial;
    p.velocity = sqrt(max(gravity, 0.0) / radius) * tangent;
    return p;
}

float3 Acceleration(float3 position)
{
    float inverseRadius = rsqrt(max(dot(position, position), 1e-6));
    return -gravity * position * (inverseRadius * inverseRadius * inverseRadius);
}

[numthreads(128, 1, 1)]
void Main(uint3 threadId : SV_DispatchThreadID)
{
    uint id = threadId.x;
    if (id >= count)
        return;
    bool gas = id < gasCount;
    Particle p;
    if (initialize)
        p = Spawn(id, 0, false);
    else
    {
        p = previous[id];
        if (dt > 0.0)
        {
            if (gas && dot(p.position, p.position) < innerRadius * innerRadius)
                p = Spawn(id, p.generation + 1, true);
            float3 halfVelocity = p.velocity + 0.5 * dt * Acceleration(p.position);
            if (gas)
            {
                // Smooth spatial variation keeps neighboring samples moving together.
                float3 phase = p.position.zxy * 1.6 + time * float3(0.73, 0.37, 0.59);
                // Scale turbulence by local gravity so outer orbits remain bound at the default setting.
                float localGravity = gravity / max(dot(p.position, p.position), 1.0);
                halfVelocity = (halfVelocity + dt * disturbance * localGravity * sin(phase)) / (1.0 + dt * drag);
            }
            p.position += dt * halfVelocity;
            if (gas && dot(p.position, p.position) < innerRadius * innerRadius)
                p = Spawn(id, p.generation + 1, true);
            else
                p.velocity = halfVelocity + 0.5 * dt * Acceleration(p.position);
        }
    }
    nextState[id] = p;
    float4 range = gas ? gasSizeAndLight : dustSizeAndLight;
    float4 low = gas ? gasColorLow : dustColorLow;
    float4 high = gas ? gasColorHigh : dustColorHigh;
    float size = lerp(range.x, range.y, Sample(p.seed + 4));
    float4 color = lerp(low, high, Sample(p.seed + 5));
    float brightness = Sample(p.seed + 6);
    if (gas)
    {
        // A procedural density variation keeps the broad color bands visible as the gas circulates.
        float safeInner = max(innerRadius, 0.05);
        float safeOuter = max(outerRadius, safeInner * 1.3);
        float2 plane = p.position.xy;
        float radius = length(p.position);
        float phi = dot(plane, plane) > 1e-10 ? atan2(plane.y, plane.x) : 0.0;
        float phase = 2.0 * (phi - 2.2 * log(max(radius, 0.01) / safeInner) - time * 0.085);
        float arm = 0.5 + 0.5 * cos(phase + 0.38 * sin(2.4 * radius));
        float envelope = (0.20 + 0.80 * arm * arm) *
            (1.0 - 0.85 * smoothstep(safeOuter * 0.80, safeOuter, radius));
        float hot = 1.0 - smoothstep(safeInner, safeInner * 3.5, radius);
        color.rgb = lerp(color.rgb, float3(1.0, 0.38, 0.15), hot * 0.85);
        color.a *= (0.15 + 0.85 * envelope) * (1 + hot * 3);
    }
    else
    {
        // Retain a small population of bright stars without washing out the cloud.
        brightness = pow(brightness, 18.0);
        float radius = length(p.position);
        color.a *= 1.0 - 0.87 * smoothstep(outerRadius * 0.7, outerRadius, radius);
    }
    color.a *= lerp(range.z, range.w, brightness);
    instances.Store4(id * 32, asuint(float4(p.position, size)));
    instances.Store4(id * 32 + 16, asuint(color));
}
