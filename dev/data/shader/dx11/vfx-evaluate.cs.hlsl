struct BirthRange
{
    uint begin, end, cycle, first;
    float firstAge, interval;
    uint eventId, reserved;
};

StructuredBuffer<BirthRange> births : register(t0);
RWByteAddressBuffer instances : register(u0);

cbuffer ComputeParams : register(b0)
{
    uint firstInstance, candidateCount, firstRange, rangeCount;
    uint seed, layerSalt, shape, mode;
    row_major float4x4 localToWorld;
    float4 cameraRight, cameraUp;
    float4 originRadius, extentOrbit, directionCosCone, accelerationDrag;
    float4 normalAspect, lifeSpeed, anglesStretch, wobbleFrequencyScaleIntensity;
    float4 startColor, endColor;
    // Two (time, value) keys per row. Short curves repeat the final key.
    row_major float4x4 diameterCurve, opacityCurve, brightnessCurve, dissolveCurve;
};

static const float Tau = 6.28318530718;

uint Hash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

float Random(uint key, uint channel)
{
    return float(Hash(key + channel) >> 8) * (1.0 / 16777216.0);
}

float Curve(float4x4 keys, float t)
{
    float2 prev = keys[0].xy;
    float value = prev.y;
    [unroll] for (int i = 1; i < 8; ++i)
    {
        float2 next = (i & 1) ? keys[i / 2].zw : keys[i / 2].xy;
        value = lerp(value, next.y, saturate((t - prev.x) / max(next.x - prev.x, 1e-7)));
        prev = next;
    }
    return value;
}

float3 Tangent(float3 n)
{
    return normalize(cross(abs(n.y) < 0.99 ? float3(0,1,0) : float3(0,0,1), n));
}

float3 Rotate(float3 v, float3 axis, float s, float c)
{
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1 - c);
}

void Motion(uint key, float age, out float3 p, out float3 velocity)
{
    float3 axis = directionCosCone.xyz;
    float3 x = Tangent(axis);
    float3 y = cross(axis, x);
    float azimuth = Tau * Random(key, 1);
    float3 radial = x * cos(azimuth) + y * sin(azimuth);
    p = 0;
    if (shape == 1) p = radial * originRadius.w;
    else if (shape == 2)
    {
        float z = Random(key, 2) * 2 - 1;
        p = (radial * sqrt(saturate(1 - z*z)) + axis * z)
            * (originRadius.w * pow(Random(key, 3), 1.0/3.0));
    }
    else if (shape == 3)
        p = extentOrbit.xyz * (2 * float3(Random(key, 1), Random(key, 2), Random(key, 3)) - 1);

    float phi = Tau * Random(key, 4);
    float cone = lerp(directionCosCone.w, 1.0, Random(key, 5));
    float3 dir = axis * cone + (x * cos(phi) + y * sin(phi)) * sqrt(saturate(1 - cone*cone));
    float3 v0 = dir * lerp(lifeSpeed.z, lifeSpeed.w, Random(key, 6));
    // Closed form of dv/dt = a - drag*v. The series avoids cancellation at small drag*t.
    float drag = accelerationDrag.w;
    float k = drag * age;
    float decay = exp(-k);
    float travel, fall;
    if (k < 0.02)
    {
        travel = age * (1 - k * (0.5 - k / 6));
        fall = age * age * (0.5 - k * (1.0/6.0 - k / 24));
    }
    else
    {
        travel = (1 - decay) / drag;
        fall = (age - travel) / drag;
    }
    p += v0 * travel + accelerationDrag.xyz * fall;
    velocity = v0 * decay + accelerationDrag.xyz * travel;

    float frequency = wobbleFrequencyScaleIntensity.y;
    float phase = Tau * Random(key, 7);
    float3 sway = radial * (0.5 * wobbleFrequencyScaleIntensity.x);
    p += sway * (sin(phase + age * frequency) - sin(phase));
    velocity += sway * frequency * cos(phase + age * frequency);
    float orbit = extentOrbit.w;
    float s, c;
    sincos(orbit * age, s, c);
    p = Rotate(p, axis, s, c);
    velocity = Rotate(velocity, axis, s, c) + cross(axis, p) * orbit;
    p += originRadius.xyz;
}

[numthreads(64,1,1)]
void Main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= candidateCount) return;

    // A layer can span several loop boundaries, including partially expired bursts.
    uint lo = firstRange, hi = firstRange + rangeCount - 1;
    [loop] while (lo < hi)
    {
        uint mid = (lo + hi) / 2;
        if (id.x < births[mid].end) hi = mid;
        else lo = mid + 1;
    }
    BirthRange batch = births[lo];
    uint index = id.x - batch.begin;
    uint key = Hash(Hash(Hash(Hash(seed) ^ layerSalt) ^ batch.cycle) ^ batch.eventId);
    key = Hash(key ^ (batch.first + index));
    float age = max(0, batch.firstAge - index * batch.interval);
    float lifetime = lerp(lifeSpeed.x, lifeSpeed.y, Random(key, 0));
    uint offset = 64 * (firstInstance + id.x);
    if (age >= lifetime)
    {
        // Never expose stale geometry from a previous, longer-lived candidate.
        instances.Store4(offset, 0);
        instances.Store4(offset + 16, 0);
        instances.Store4(offset + 32, 0);
        instances.Store4(offset + 48, 0);
        return;
    }

    float t = saturate(age / lifetime);
    float3 p, velocity;
    Motion(key, age, p, velocity);
    float scale = wobbleFrequencyScaleIntensity.z;
    float3 center = mul(float4(p * scale, 1), localToWorld).xyz;
    float3 right = cameraRight.xyz, up = cameraUp.xyz;
    float width = scale * Curve(diameterCurve, t);
    float height = width / normalAspect.w;
    float angle = lerp(anglesStretch.x, anglesStretch.y, Random(key, 8)) + age * anglesStretch.z;
    if (mode == 2)
    {
        float3 tangent = Tangent(normalAspect.xyz);
        right = mul(float4(tangent, 0), localToWorld).xyz;
        up = mul(float4(cross(normalAspect.xyz, tangent), 0), localToWorld).xyz;
    }
    else
    {
        float sizeScale = max(length(localToWorld[0].xyz), length(localToWorld[1].xyz));
        width *= sizeScale;
        height *= sizeScale;
        if (mode == 1)
        {
            float3 v = mul(float4(velocity * scale, 0), localToWorld).xyz;
            float2 screen = float2(dot(v, right), dot(v, up));
            float speed = length(screen);
            if (speed > 1e-6)
            {
                width += speed * anglesStretch.w;
                angle += atan2(screen.y, screen.x);
            }
        }
    }
    float s, c;
    sincos(angle, s, c);
    float3 halfX = (right * c + up * s) * (0.5 * width);
    float3 halfY = (up * c - right * s) * (0.5 * height);
    float4 color = lerp(startColor, endColor, t);
    color.rgb *= wobbleFrequencyScaleIntensity.w * Curve(brightnessCurve, t);
    color.a *= Curve(opacityCurve, t);
    instances.Store4(offset, asuint(float4(center, Curve(dissolveCurve, t))));
    instances.Store4(offset + 16, asuint(float4(halfX, age)));
    instances.Store4(offset + 32, asuint(float4(halfY, t)));
    instances.Store4(offset + 48, asuint(color));
}
