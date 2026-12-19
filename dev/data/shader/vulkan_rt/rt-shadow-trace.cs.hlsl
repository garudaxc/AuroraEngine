cbuffer ComputeParams : register(b0)
{
    float4 InvViewProjRow0;
    float4 InvViewProjRow1;
    float4 InvViewProjRow2;
    float4 InvViewProjRow3;
    float3 LightDirection;
    float LightTanRadius;
    uint TargetWidth;
    uint TargetHeight;
    uint SampleCount;
    uint FrameIndex;
    float Bias;
    float MaxDistance;
    float Pad0;
    float Pad1;
};

RaytracingAccelerationStructure SceneTLAS : register(t0);
Texture2D<float> DepthTexture : register(t1);
Texture2D<float4> NormalTexture : register(t2);
RWTexture2D<float> RawShadowOutput : register(u0);

static const float TwoPi = 6.28318530718;

float InterleavedGradientNoise(float2 pixel, uint frame)
{
    const float2 shifted = pixel + float(frame % 64u) * float2(47.0, 17.0);
    return frac(52.9829189 * frac(dot(shifted, float2(0.06711056, 0.00583715))));
}

void BuildOrthonormalBasis(float3 n, out float3 tangent, out float3 bitangent)
{
    if (n.z < -0.9999999)
    {
        tangent = float3(0.0, -1.0, 0.0);
        bitangent = float3(-1.0, 0.0, 0.0);
        return;
    }
    const float a = 1.0 / (1.0 + n.z);
    const float b = -n.x * n.y * a;
    tangent = float3(1.0 - n.x * n.x * a, b, -n.x);
    bitangent = float3(b, 1.0 - n.y * n.y * a, -n.y);
}

[numthreads(8, 8, 1)]
void Main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;
    if (pixel.x >= TargetWidth || pixel.y >= TargetHeight)
        return;

    const float4 normalSample = NormalTexture.Load(int3(pixel, 0));
    const float depth = DepthTexture.Load(int3(pixel, 0));
    if (normalSample.a < 0.5 || depth >= 1.0 || dot(normalSample.xyz, normalSample.xyz) < 1e-6)
    {
        RawShadowOutput[pixel] = 1.0;
        return;
    }

    const float2 uv = (float2(pixel) + 0.5) / float2(TargetWidth, TargetHeight);
    // Match RenderDeviceVulkan negative-height viewport Y flip.
    const float3 ndc = float3(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth);
    const float4 worldH = ndc.x * InvViewProjRow0 + ndc.y * InvViewProjRow1 +
        ndc.z * InvViewProjRow2 + InvViewProjRow3;
    const float invW = abs(worldH.w) > 1e-6 ? (1.0 / worldH.w) : 1.0;
    const float3 worldPos = worldH.xyz * invW;
    const float3 normal = normalize(normalSample.xyz);
    const float3 lightDir = normalize(LightDirection);
    const float ndotl = dot(normal, lightDir);
    if (ndotl <= 0.0)
    {
        RawShadowOutput[pixel] = 0.0;
        return;
    }

    const float safeBias = max(Bias, 0.0001);
    const float safeMaxDist = max(MaxDistance, 0.1);
    const float3 origin = worldPos +
        normal * (safeBias * (1.0 + 1.5 * (1.0 - saturate(ndotl)))) +
        lightDir * (safeBias * 0.25);

    if (LightTanRadius <= 1e-5)
    {
        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = lightDir;
        ray.TMin = safeBias * 0.25;
        ray.TMax = safeMaxDist;

        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        query.TraceRayInline(SceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
        query.Proceed();

        RawShadowOutput[pixel] = (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.0 : 1.0;
        return;
    }

    float3 lightT;
    float3 lightB;
    BuildOrthonormalBasis(lightDir, lightT, lightB);

    const float baseNoise = InterleavedGradientNoise(float2(pixel), FrameIndex);
    const float baseAngle = InterleavedGradientNoise(float2(pixel) + float2(19.0, 37.0), FrameIndex);
    const uint samples = max(SampleCount, 1u);
    const float invSamples = 1.0 / float(samples);

    float lit = 0.0;
    for (uint i = 0u; i < samples; ++i)
    {
        const float r = sqrt(saturate(frac((float(i) + 0.5) * invSamples + baseNoise * invSamples))) * LightTanRadius;
        const float theta = TwoPi * frac(baseAngle + float(i) * 0.61803398875);
        const float3 rayDir = normalize(lightDir + lightT * (r * cos(theta)) + lightB * (r * sin(theta)));

        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = rayDir;
        ray.TMin = safeBias * 0.25;
        ray.TMax = safeMaxDist;

        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        query.TraceRayInline(SceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
        query.Proceed();

        lit += (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.0 : 1.0;
    }

    RawShadowOutput[pixel] = saturate(lit * invSamples);
}
