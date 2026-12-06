#include "Core/stdheader.h"
#include "Render/StudioEnvironment.h"
#include "Render/Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace Aurora
{
namespace
{
constexpr unsigned SkySize = 64;
constexpr unsigned SkyMipCount = 7;
constexpr unsigned SampleCount = 128;

Vector3f Unit(Vector3f v)
{
    v.Normalize();
    return v;
}

struct StudioLight
{
    Vector3f direction;
    Vector3f radiance;
    float falloff;
};

Vector3f SkyRadiance(const Vector3f& d)
{
    static const StudioLight lights[] = {
        {Unit({0.5f, -0.7f, 1.0f}), {4.8f, 4.1f, 3.3f}, 22.0f},    // Key
        {Unit({-0.65f, -0.8f, 0.24f}), {0.56f, 0.70f, 0.95f}, 9.0f}, // Fill
        {Unit({-0.55f, 0.75f, 0.45f}), {1.7f, 2.1f, 3.0f}, 35.0f},  // Rim
    };
    const float t = std::clamp(0.5f + 0.85f * d.z, 0.0f, 1.0f);
    const Vector3f ground(0.022f, 0.025f, 0.032f);
    const Vector3f ceiling(0.072f, 0.083f, 0.105f);
    auto color = ground + (ceiling - ground) * (t * t * (3.0f - 2.0f * t));
    for (const auto& light : lights)
        color += light.radiance * std::exp((d.Dot(light.direction) - 1.0f) * light.falloff);
    return color;
}

Vector3f CubeDirection(unsigned face, float u, float v)
{
    // Cubemap face order +X, -X, +Y, -Y, +Z, -Z. Texture rows run downward.
    const Vector3f directions[] = {{1, -v, -u}, {-1, -v, u}, {u, 1, v},
        {u, -1, -v}, {u, -v, 1}, {-u, -v, -1}};
    return Unit(directions[face]);
}

float RadicalInverse(unsigned bits)
{
    float result = 0.0f;
    for (float place = 0.5f; bits; bits >>= 1, place *= 0.5f)
        result += static_cast<float>(bits & 1) * place;
    return result;
}

using SampleDirections = std::array<Vector3f, SampleCount>;

SampleDirections MakeSpecularSamples(float roughness)
{
    SampleDirections directions;
    const float alpha = roughness * roughness;
    for (unsigned i = 0; i < SampleCount; ++i)
    {
        const float phi = 2.0f * Mathf::PI * i / SampleCount;
        const float v = RadicalInverse(i);
        // GGX half vectors for specular prefiltering.
        const float cosTheta = std::sqrt((1.0f - v) / (1.0f + (alpha * alpha - 1.0f) * v));
        const float sinTheta = std::sqrt(1.0f - cosTheta * cosTheta);
        directions[i] = {std::cos(phi) * sinTheta, std::sin(phi) * sinTheta, cosTheta};
    }
    return directions;
}

Vector3f FilterSpecularSky(const Vector3f& n, const SampleDirections& samples)
{
    const auto tangent = Unit((std::abs(n.z) < 0.999f ? Vector3f::UNIT_Z : Vector3f::UNIT_X).Cross(n));
    const auto bitangent = n.Cross(tangent);
    auto sum = Vector3f::ZERO;
    float weightSum = 0.0f;
    for (const auto& sample : samples)
    {
        const auto direction = tangent * sample.x + bitangent * sample.y + n * sample.z;
        // Prefilter with view equal to the reflection axis, using GGX importance sampling.
        const auto light = direction * (2.0f * sample.z) - n;
        const float weight = n.Dot(light);
        if (weight > 0.0f)
        {
            sum += SkyRadiance(light) * weight;
            weightSum += weight;
        }
    }
    return sum / weightSum;
}

std::unique_ptr<Texture> CreateRadianceCube(DiffuseShProjection& diffuse)
{
    std::array<double, SkySize * SkySize> solidAngles;
    for (unsigned y = 0; y < SkySize; ++y)
        for (unsigned x = 0; x < SkySize; ++x)
            solidAngles[y * SkySize + x] = DiffuseShProjection::CubeTexelSolidAngle(x, y, SkySize);

    std::vector<std::vector<Vector4f>> pixels(6 * SkyMipCount);
    std::vector<Texture::InitialData> initial(pixels.size());
    for (unsigned mip = 0; mip < SkyMipCount; ++mip)
    {
        const unsigned edge = SkySize >> mip;
        const auto samples = mip > 0 ? MakeSpecularSamples(static_cast<float>(mip) / (SkyMipCount - 1)) : SampleDirections{};
        for (unsigned face = 0; face < 6; ++face)
        {
            const unsigned subresource = mip + face * SkyMipCount;
            auto& texels = pixels[subresource];
            texels.reserve(edge * edge);
            for (unsigned y = 0; y < edge; ++y)
            {
                for (unsigned x = 0; x < edge; ++x)
                {
                    const auto direction = CubeDirection(face, 2.0f * (x + 0.5f) / edge - 1.0f,
                        2.0f * (y + 0.5f) / edge - 1.0f);
                    const auto rgb = mip > 0 ? FilterSpecularSky(direction, samples) : SkyRadiance(direction);
                    if (mip == 0)
                        diffuse.AddSample(direction, rgb, solidAngles[y * SkySize + x]);
                    texels.emplace_back(rgb.x, rgb.y, rgb.z, 1.0f);
                }
            }
            const uint rowPitch = edge * static_cast<uint>(sizeof(Vector4f));
            initial[subresource] = {texels.data(), size_t(rowPitch) * edge, rowPitch};
        }
    }

    Texture::Desc desc{};
    desc.nWidth = desc.nHeight = SkySize;
    desc.nDepth = 1;
    desc.nMipLevels = SkyMipCount;
    desc.nFormat = Surface::FMT_A32B32G32R32F;
    return GRenderDevice->CreateTextureCube(desc, initial.data(), initial.size());
}
} // namespace

bool StudioEnvironment::Create(std::string& error)
{
    error.clear();
    if (!GRenderDevice || GRenderDevice->GetDeviceGeneration() == 0)
    {
        error = "Render device is missing for the studio environment.";
        return false;
    }
    DiffuseShProjection diffuse;
    auto radiance = CreateRadianceCube(diffuse);
    if (!radiance)
    {
        error = "Could not create the studio environment cubemap.";
        return false;
    }
    radiance_ = std::move(radiance);
    diffuseCoefficients_ = diffuse.ConvolveLambert();
    return true;
}

void StudioEnvironment::Reset()
{
    radiance_.reset();
}

bool StudioEnvironment::BindLighting(const ShaderProgram& program,
    ShaderProgram::Parameters& view, ShaderProgram::Parameters& material, std::string& error) const
{
    if (program.FindShaderResource(ShaderValueType::TextureCube, "EnvironmentDiffuse"))
    {
        error = "This HDR Shader uses the legacy diffuse cubemap. Rebuild the Shader pack from the current sources.";
        return false;
    }
    for (size_t i = 0; i < diffuseCoefficients_.size(); ++i)
    {
        const auto name = "EnvironmentSH" + std::to_string(i);
        const auto coefficient = program.Find(ShaderScope::View, name);
        if (coefficient && (!radiance_ || !view.Set(coefficient, diffuseCoefficients_[i])))
        {
            error = "Could not bind the studio environment coefficient " + name + ".";
            return false;
        }
    }
    const auto radiance = program.FindShaderResource(ShaderValueType::TextureCube, "EnvironmentRadiance");
    const auto sampler = program.FindShaderResource(ShaderValueType::Sampler, "EnvironmentSampler");
    if ((radiance && (!radiance_ || !material.SetTexture(radiance, radiance_.get()))) ||
        (sampler && !material.SetSampler(sampler, &Sampler)))
    {
        error = "Could not bind the studio environment radiance or sampler.";
        return false;
    }
    return true;
}

} // namespace Aurora
