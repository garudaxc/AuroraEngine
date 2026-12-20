// Edge-stopping 5x5 A-Trous wavelet spatial denoiser for RT directional shadows.
// Dispatched across ping-pong passes with StepSize = 1, 2, 4, ... to widen support cheaply.
cbuffer ComputeParams : register(b0)
{
    uint TargetWidth;
    uint TargetHeight;
    uint StepSize;     // Kernel dilation stride in pixels (2^pass).
    uint Pad0;
    float DepthSigma;  // Edge-stopping depth tolerance (scaled by distance).
    float NormalSigma; // Cosine-power exponent controlling normal edge sensitivity.
    float Pad1;
    float Pad2;
};

Texture2D<float> InputShadow : register(t0);
Texture2D<float> DepthTexture : register(t1);
Texture2D<float4> NormalTexture : register(t2);
RWTexture2D<float> OutputShadow : register(u0);

// Separable 1D B3-spline wavelet weights: [1, 4, 6, 4, 1] / 16.
static const float KernelWeights[5] = { 0.0625, 0.25, 0.375, 0.25, 0.0625 };

[numthreads(8, 8, 1)]
void Main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (pixel.x >= int(TargetWidth) || pixel.y >= int(TargetHeight))
        return;

    const float4 centerNormalSample = NormalTexture.Load(int3(pixel, 0));
    const float centerDepth = DepthTexture.Load(int3(pixel, 0));
    const float centerShadow = InputShadow.Load(int3(pixel, 0));
    // Bypass background/sky pixels so they stay fully lit.
    if (centerNormalSample.a < 0.5 || centerDepth >= 1.0 ||
        dot(centerNormalSample.xyz, centerNormalSample.xyz) < 1e-6)
    {
        OutputShadow[pixel] = 1.0;
        return;
    }

    const float3 centerNormal = normalize(centerNormalSample.xyz);
    const int step = int(max(StepSize, 1u));
    // Tighten depth rejection near the far plane to compensate for non-linear depth compression.
    const float depthScale = max(DepthSigma * max(1.0 - centerDepth, 0.001), 1e-5);
    const float normalExp = max(NormalSigma, 1.0);
    const int2 maxCoord = int2(int(TargetWidth) - 1, int(TargetHeight) - 1);

    float sum = 0.0;
    float weightSum = 0.0;
    [unroll]
    for (int dy = -2; dy <= 2; ++dy)
    {
        [unroll]
        for (int dx = -2; dx <= 2; ++dx)
        {
            const int2 tap = clamp(pixel + int2(dx, dy) * step, int2(0, 0), maxCoord);
            const float4 nSample = NormalTexture.Load(int3(tap, 0));
            if (nSample.a < 0.5 || dot(nSample.xyz, nSample.xyz) < 1e-6)
                continue;
            const float dSample = DepthTexture.Load(int3(tap, 0));
            if (dSample >= 1.0)
                continue;

            // Joint bilateral weight: 2D B3-spline spatial * exponential depth * cosine-power normal.
            const float kWeight = KernelWeights[dx + 2] * KernelWeights[dy + 2];
            const float dWeight = exp(-abs(dSample - centerDepth) / depthScale);
            const float nDot = saturate(dot(centerNormal, normalize(nSample.xyz)));
            const float nWeight = pow(nDot, normalExp);
            const float w = kWeight * dWeight * nWeight;

            sum += InputShadow.Load(int3(tap, 0)) * w;
            weightSum += w;
        }
    }

    // Fall back to the unfiltered center sample if all neighbors were rejected.
    OutputShadow[pixel] = weightSum > 1e-5 ? saturate(sum / weightSum) : centerShadow;
}
