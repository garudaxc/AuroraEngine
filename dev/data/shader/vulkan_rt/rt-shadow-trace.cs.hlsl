// Inline VK_KHR_ray_query directional shadow trace pass.
// Outputs raw visibility (0 = occluded, 1 = lit) for the A-Trous denoiser.
cbuffer ComputeParams : register(b0)
{
    // Rows of the inverse View-Projection matrix (row-vector convention: ndc * InvViewProj).
    float4 InvViewProjRow0;
    float4 InvViewProjRow1;
    float4 InvViewProjRow2;
    float4 InvViewProjRow3;
    float3 LightDirection; // Unit vector pointing from surface toward the light.
    float LightTanRadius;  // tan(angularRadius); values <= 1e-5 select hard shadows.
    uint TargetWidth;
    uint TargetHeight;
    uint SampleCount;
    uint FrameIndex;       // Monotonic counter driving temporal IGN jitter.
    float Bias;            // World-space origin offset to reduce self-intersection.
    float MaxDistance;
    float Pad0;
    float Pad1;
};

RaytracingAccelerationStructure SceneTLAS : register(t0);
Texture2D<float> DepthTexture : register(t1);
Texture2D<float4> NormalTexture : register(t2); // RGB = world normal, A = 1 for valid geometry.
RWTexture2D<float> RawShadowOutput : register(u0);

static const float TwoPi = 6.28318530718;

// Jimenez (2014) Interleaved Gradient Noise with a 64-frame temporal pixel shift
// to break up structured banding before spatial denoising.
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
        RawShadowOutput[pixel] = 1.0;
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
    const float3 lightDir = normalize(LightDirection);
    const float ndotl = dot(normal, lightDir);
    // Surfaces facing away from the light are self-shadowed; skip tracing.
    if (ndotl <= 0.0)
    {
        RawShadowOutput[pixel] = 0.0;
        return;
    }

    // Scale normal offset up at grazing angles to prevent terminator acne,
    // plus a small push along the light direction.
    const float safeBias = max(Bias, 0.0001);
    const float safeMaxDist = max(MaxDistance, 0.1);
    const float3 origin = worldPos +
        normal * (safeBias * (1.0 + 1.5 * (1.0 - saturate(ndotl)))) +
        lightDir * (safeBias * 0.25);

    // Hard shadow fast path: single binary visibility ray toward the light.
    if (LightTanRadius <= 1e-5)
    {
        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = lightDir;
        ray.TMin = safeBias * 0.25;
        ray.TMax = safeMaxDist;

        // Shadow rays only need binary occlusion, so accept the first hit and skip procedurals.
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        query.TraceRayInline(SceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
        query.Proceed();

        RawShadowOutput[pixel] = (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.0 : 1.0;
        return;
    }

    // Soft shadow path: build a tangent frame around the light cone axis.
    float3 lightT;
    float3 lightB;
    BuildOrthonormalBasis(lightDir, lightT, lightB);

    // Two decorrelated IGN seeds (offset by (19, 37)) for radial and angular jitter.
    const float baseNoise = InterleavedGradientNoise(float2(pixel), FrameIndex);
    const float baseAngle = InterleavedGradientNoise(float2(pixel) + float2(19.0, 37.0), FrameIndex);
    const uint samples = max(SampleCount, 1u);
    const float invSamples = 1.0 / float(samples);

    float lit = 0.0;
    for (uint i = 0u; i < samples; ++i)
    {
        // Stratified uniform-area disc radius (sqrt) with golden-ratio conjugate azimuth steps.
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
