#ifndef GA_ENVIRONMENT_HLSLI
#define GA_ENVIRONMENT_HLSLI

TextureCube EnvironmentRadiance : register(t6);
SamplerState EnvironmentSampler : register(s1);

cbuffer ViewParams_Environment : register(b4)
{
    float3 EnvironmentSH0;
    float3 EnvironmentSH1;
    float3 EnvironmentSH2;
    float3 EnvironmentSH3;
    float3 EnvironmentSH4;
    float3 EnvironmentSH5;
    float3 EnvironmentSH6;
    float3 EnvironmentSH7;
    float3 EnvironmentSH8;
};

float3 SampleDiffuseEnvironment(float3 normal)
{
    // The projection already includes the Lambert convolution and the division by pi.
    // Match the real SH basis and coefficient order in DiffuseSphericalHarmonics.cpp.
    float x = normal.x;
    float y = normal.y;
    float z = normal.z;
    float3 diffuse = 0.282094791774 * EnvironmentSH0 +
        0.488602511903 * (EnvironmentSH1 * y + EnvironmentSH2 * z + EnvironmentSH3 * x) +
        1.092548430592 * (EnvironmentSH4 * (x * y) + EnvironmentSH5 * (y * z) + EnvironmentSH7 * (x * z)) +
        0.315391565253 * EnvironmentSH6 * (3.0 * z * z - 1.0) +
        0.546274215296 * EnvironmentSH8 * (x * x - y * y);
    return max(diffuse, 0.0);
}

float3 SampleSpecularEnvironment(float3 reflection, float roughness)
{
    uint width, height, levels;
    EnvironmentRadiance.GetDimensions(0, width, height, levels);
    return EnvironmentRadiance.SampleLevel(EnvironmentSampler, reflection, roughness * (levels - 1)).rgb;
}

#endif
