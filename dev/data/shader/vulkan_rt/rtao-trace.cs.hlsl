// Inline VK_KHR_ray_query hemisphere ambient occlusion pass.
// Outputs raw AO (0 = occluded, 1 = unoccluded) for the A-Trous denoiser.
cbuffer ComputeParams : register(b0)
{
    // Rows of the inverse View-Projection matrix (row-vector convention: ndc * InvViewProj).
    float4 InvViewProjRow0;
    float4 InvViewProjRow1;
    float4 InvViewProjRow2;
    float4 InvViewProjRow3;
    uint TargetWidth;
    uint TargetHeight;
    uint SampleCount;
    uint FrameIndex; // Monotonic counter driving temporal IGN jitter.
    float Radius;    // Maximum occlusion ray distance (TMax) in world units.
    float Bias;      // Normal-direction origin offset to avoid self-intersection.
    float Power;     // Exponent shaping AO contrast curve.
    float Pad0;
};

RaytracingAccelerationStructure SceneTLAS : register(t0);
Texture2D<float> DepthTexture : register(t1);
Texture2D<float4> NormalTexture : register(t2); // RGB = world normal, A = 1 for valid geometry.
RWTexture2D<float> RawAoOutput : register(u0);

static const float Pi = 3.14159265359;
static const float TwoPi = 6.28318530718;

// Jimenez (2014) Interleaved Gradient Noise with a 64-frame temporal pixel shift
// to break up structured patterns before spatial denoising.
float InterleavedGradientNoise(float2 pixel, uint frame)
{
    const float2 shifted = pixel + float(frame % 64u) * float2(47.0, 17.0);
    return frac(52.9829189 * frac(dot(shifted, float2(0.06711056, 0.00583715))));
}

// Branchless orthonormal basis around unit vector n (Duff et al. / Frisvad revision)
// with an explicit fallback at the -Z singularity.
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

// Malley's method: project a uniform unit disc vertically onto the hemisphere
// so PDF = cos(theta) / pi, cancelling the cosine weight in the AO integral.
float3 CosineSampleHemisphere(float u1, float u2)
{
    const float r = sqrt(saturate(u1));
    const float theta = TwoPi * u2;
    return float3(r * cos(theta), r * sin(theta), sqrt(saturate(1.0 - u1)));
}

[numthreads(8, 8, 1)]
void Main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;
    if (pixel.x >= TargetWidth || pixel.y >= TargetHeight)
        return;

    const float4 normalSample = NormalTexture.Load(int3(pixel, 0));
    const float depth = DepthTexture.Load(int3(pixel, 0));
    // Early-out for cleared sky/background pixels (alpha=0, far depth, or invalid normal).
    if (normalSample.a < 0.5 || depth >= 1.0 || dot(normalSample.xyz, normalSample.xyz) < 1e-6)
    {
        RawAoOutput[pixel] = 1.0;
        return;
    }

    // Reconstruct world position from pixel center via row-vector InvViewProj.
    const float2 uv = (float2(pixel) + 0.5) / float2(TargetWidth, TargetHeight);
    // Match RenderDeviceVulkan negative-height viewport Y flip.
    const float3 ndc = float3(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth);
    const float4 worldH = ndc.x * InvViewProjRow0 + ndc.y * InvViewProjRow1 +
        ndc.z * InvViewProjRow2 + InvViewProjRow3;
    const float invW = abs(worldH.w) > 1e-6 ? (1.0 / worldH.w) : 1.0;
    const float3 worldPos = worldH.xyz * invW;
    const float3 normal = normalize(normalSample.xyz);

    float3 tangent;
    float3 bitangent;
    BuildOrthonormalBasis(normal, tangent, bitangent);

    // Two decorrelated IGN seeds (offset by (19, 37)) for radial and angular jitter.
    const float baseNoise = InterleavedGradientNoise(float2(pixel), FrameIndex);
    const float baseAngle = InterleavedGradientNoise(float2(pixel) + float2(19.0, 37.0), FrameIndex);
    const uint samples = max(SampleCount, 1u);
    const float invSamples = 1.0 / float(samples);
    const float safeRadius = max(Radius, 0.001);
    const float safeBias = max(Bias, 0.0001);
    const float3 origin = worldPos + normal * safeBias;

    float occlusion = 0.0;
    for (uint i = 0u; i < samples; ++i)
    {
        // Stratified radial u1 with golden-ratio conjugate azimuth u2.
        const float u1 = frac((float(i) + 0.5) * invSamples + baseNoise * invSamples);
        const float u2 = frac(baseAngle + float(i) * 0.61803398875);
        const float3 localDir = CosineSampleHemisphere(u1, u2);
        const float3 rayDir = normalize(tangent * localDir.x + bitangent * localDir.y + normal * localDir.z);

        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = rayDir;
        ray.TMin = safeBias * 0.25;
        ray.TMax = safeRadius;

        // First-hit inline query suffices since occlusion uses a smooth range falloff on hitT.
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        query.TraceRayInline(SceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
        query.Proceed();

        if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            // Smoothly fade occlusion to zero at safeRadius to avoid hard range cutoffs.
            const float hitT = query.CommittedRayT();
            const float distAtten = 1.0 - smoothstep(0.0, safeRadius, hitT);
            occlusion += distAtten;
        }
    }

    // Apply contrast exponent to the average unoccluded fraction.
    const float ao = pow(saturate(1.0 - occlusion * invSamples), max(Power, 0.1));
    RawAoOutput[pixel] = ao;
}
