#include "Core/stdheader.h"
#include "Core/StartupProfiler.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Render/Environment/PhysicalSky.h"
#include "Render/RHI/Renderer.h"
#include "stb/stb_image.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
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

Vector3f SkyRadiance(const Vector3f& d, const EnvironmentSettings& settings)
{
    if (settings.studioLights)
    {
        static const StudioLight lights[] = {
            {Unit({0.5f, -0.7f, 1.0f}), {4.8f, 4.1f, 3.3f}, 22.0f},    // Key
            {Unit({-0.65f, -0.8f, 0.24f}), {0.56f, 0.70f, 0.95f}, 9.0f}, // Fill
            {Unit({-0.55f, 0.75f, 0.45f}), {1.7f, 2.1f, 3.0f}, 35.0f},  // Rim
        };
        const float t = std::clamp(0.5f + 0.85f * d.z, 0.0f, 1.0f);
        auto color = settings.groundColor + (settings.zenithColor - settings.groundColor) * (t * t * (3.0f - 2.0f * t));
        for (const auto& light : lights)
            color += light.radiance * std::exp((d.Dot(light.direction) - 1.0f) * light.falloff);
        return color;
    }

    const float z = d.z;
    Vector3f color;
    if (z >= 0.0f)
    {
        const float t = std::pow(std::clamp(z, 0.0f, 1.0f), 0.55f);
        color = settings.horizonColor + (settings.zenithColor - settings.horizonColor) * t;
    }
    else
    {
        const float t = std::pow(std::clamp(-z, 0.0f, 1.0f), 0.65f);
        color = settings.horizonColor + (settings.groundColor - settings.horizonColor) * t;
    }

    const float horizonBand = std::exp(-std::abs(z) * 14.0f) * settings.horizonGlow;
    color += settings.horizonColor * horizonBand;

    const Vector3f sunDir = Unit(settings.sunDirection);
    const float sunDot = (std::max)(0.0f, d.Dot(sunDir));
    color += settings.sunRadiance * std::exp((sunDot - 1.0f) * settings.sunFalloff);
    color += settings.sunRadiance * (0.12f * std::pow(sunDot, 6.0f));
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

Vector3f FilterSpecularSky(const Vector3f& n, const SampleDirections& samples,
    const EnvironmentSettings& settings)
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
            sum += SkyRadiance(light, settings) * weight;
            weightSum += weight;
        }
    }
    return sum / weightSum;
}

struct EquirectHdrImage
{
    int width = 0;
    int height = 0;
    std::vector<float> rgb;

    Vector3f Sample(const Vector3f& dir) const
    {
        if (width <= 0 || height <= 0 || rgb.empty())
            return Vector3f::ZERO;
        // Aurora is Z-up (+X right, -Y forward, +Z up).
        const float phi = std::atan2(dir.y, dir.x);
        const float theta = std::acos(std::clamp(dir.z, -1.0f, 1.0f));
        float u = 0.5f - phi * (0.5f / Mathf::PI);
        u = u - std::floor(u);
        const float v = std::clamp(theta / Mathf::PI, 0.0f, 1.0f);

        const float fx = u * static_cast<float>(width - 1);
        const float fy = v * static_cast<float>(height - 1);
        const int x0 = static_cast<int>(fx);
        const int y0 = static_cast<int>(fy);
        const int x1 = (x0 + 1) % width;
        const int y1 = (std::min)(y0 + 1, height - 1);
        const float tx = fx - static_cast<float>(x0);
        const float ty = fy - static_cast<float>(y0);

        auto fetch = [&](int x, int y) -> Vector3f {
            const size_t idx = (static_cast<size_t>(y) * width + x) * 3u;
            const float r = std::isfinite(rgb[idx]) ? std::clamp(rgb[idx], 0.0f, 64.0f) : 0.0f;
            const float g = std::isfinite(rgb[idx + 1]) ? std::clamp(rgb[idx + 1], 0.0f, 64.0f) : 0.0f;
            const float b = std::isfinite(rgb[idx + 2]) ? std::clamp(rgb[idx + 2], 0.0f, 64.0f) : 0.0f;
            return {r, g, b};
        };

        const Vector3f top = fetch(x0, y0) * (1.0f - tx) + fetch(x1, y0) * tx;
        const Vector3f bot = fetch(x0, y1) * (1.0f - tx) + fetch(x1, y1) * tx;
        return top * (1.0f - ty) + bot * ty;
    }
};

Vector3f FilterSpecularHdr(const Vector3f& n, const SampleDirections& samples,
    const EquirectHdrImage& hdr)
{
    const auto tangent = Unit((std::abs(n.z) < 0.999f ? Vector3f::UNIT_Z : Vector3f::UNIT_X).Cross(n));
    const auto bitangent = n.Cross(tangent);
    auto sum = Vector3f::ZERO;
    float weightSum = 0.0f;
    for (const auto& sample : samples)
    {
        const auto h = tangent * sample.x + bitangent * sample.y + n * sample.z;
        const auto light = h * (2.0f * sample.z) - n;
        const float weight = n.Dot(light);
        if (weight > 0.0f)
        {
            sum += hdr.Sample(light) * weight;
            weightSum += weight;
        }
    }
    return weightSum > 0.0f ? (sum / weightSum) : hdr.Sample(n);
}

std::unique_ptr<Texture> CreateRadianceCubeFromHdr(DiffuseShProjection& diffuse,
    const EquirectHdrImage& hdr, const EquirectHdrImage* diffuseMap, float diffuseGain, float radianceGain)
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
                    const auto rgb = mip > 0
                        ? FilterSpecularHdr(direction, samples, hdr)
                        : hdr.Sample(direction);
                    if (mip == 0)
                        diffuse.AddSample(direction, (diffuseMap ? diffuseMap->Sample(direction) : rgb) * diffuseGain,
                            solidAngles[y * SkySize + x]);
                    texels.emplace_back(rgb.x * radianceGain, rgb.y * radianceGain, rgb.z * radianceGain, 1.0f);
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

float GeometrySchlickGgxIbl(float ndotv, float roughness)
{
    const float a = roughness;
    const float k = (a * a) * 0.5f;
    return ndotv / (ndotv * (1.0f - k) + k);
}

float GeometrySmithIbl(float ndotv, float ndotl, float roughness)
{
    return GeometrySchlickGgxIbl(ndotv, roughness) * GeometrySchlickGgxIbl(ndotl, roughness);
}

float CharlieD(float ndoth, float roughness)
{
    const float alpha = (std::max)(0.02f, roughness * roughness);
    const float invAlpha = 1.0f / alpha;
    const float cos2h = ndoth * ndoth;
    const float sin2h = (std::max)(1.0f - cos2h, 0.0078125f);
    return (2.0f + invAlpha) * std::pow(sin2h, invAlpha * 0.5f) / (2.0f * Mathf::PI);
}

float CharlieLambda(float x, float r)
{
    const float t = (1.0f - r) * (1.0f - r);
    const float a = 25.3245f * (1.0f - t) + 21.5473f * t;
    const float b = 3.32435f * (1.0f - t) + 3.82987f * t;
    const float c = 0.16801f * (1.0f - t) + 0.19823f * t;
    const float d = -1.27393f * (1.0f - t) + (-1.97760f) * t;
    const float e = -4.85967f * (1.0f - t) + (-4.32054f) * t;
    return a / (1.0f + b * std::pow(x, c)) + d * x + e;
}

float CharlieVisibility(float ndotv, float ndotl, float roughness)
{
    const float r = std::clamp(roughness, 0.05f, 1.0f);
    const float lv = ndotv < 0.5f
        ? std::exp(CharlieLambda(ndotv, r))
        : std::exp(2.0f * CharlieLambda(0.5f, r) - CharlieLambda(1.0f - ndotv, r));
    const float ll = ndotl < 0.5f
        ? std::exp(CharlieLambda(ndotl, r))
        : std::exp(2.0f * CharlieLambda(0.5f, r) - CharlieLambda(1.0f - ndotl, r));
    return 1.0f / ((std::max)(1e-4f, (1.0f + lv + ll) * (4.0f * ndotv * ndotl)));
}

uint16_t FloatToHalfCpu(float value)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = (bits >> 16) & 0x8000u;
    const uint32_t exp = (bits >> 23) & 0xffu;
    uint32_t mant = bits & 0x7fffffu;
    if (exp == 0xffu)
        return static_cast<uint16_t>(sign | 0x7c00u | (mant ? 0x0200u : 0u));
    const int unbiased = static_cast<int>(exp) - 127 + 15;
    if (unbiased >= 31)
        return static_cast<uint16_t>(sign | 0x7c00u);
    if (unbiased <= 0)
    {
        if (unbiased < -10)
            return static_cast<uint16_t>(sign);
        mant = (mant | 0x800000u) >> (1 - unbiased);
        return static_cast<uint16_t>(sign | ((mant + 0x1000u) >> 13));
    }
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(unbiased) << 10) | ((mant + 0x1000u) >> 13));
}

std::unique_ptr<Texture> CreateRadianceCube(DiffuseShProjection& diffuse, const EnvironmentSettings& settings)
{
    GA_STARTUP_SCOPE("studio_env.radiance_cube", "render");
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
                    const auto rgb = mip > 0
                        ? FilterSpecularSky(direction, samples, settings)
                        : SkyRadiance(direction, settings);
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

EnvironmentSettings MakeEnvironmentPreset(EnvironmentPreset preset)
{
    EnvironmentSettings settings;
    if (preset == EnvironmentPreset::OutdoorDay)
    {
        settings.zenithColor = Vector3f(0.18f, 0.42f, 0.88f);
        settings.horizonColor = Vector3f(0.68f, 0.78f, 0.90f);
        settings.groundColor = Vector3f(0.14f, 0.16f, 0.19f);
        settings.sunDirection = Unit(Vector3f(0.45f, -0.55f, 0.70f));
        settings.sunRadiance = Vector3f(5.5f, 4.9f, 4.0f);
        settings.sunFalloff = 32.0f;
        settings.horizonGlow = 0.25f;
        settings.studioLights = false;
    }
    return settings;
}

bool StudioEnvironment::Create(std::string& error)
{
    return Create(EnvironmentPreset::Studio, error);
}

bool StudioEnvironment::Create(EnvironmentPreset preset, std::string& error)
{
    return Create(MakeEnvironmentPreset(preset), error);
}

void StudioEnvironment::GenerateBrdfLutTable(unsigned size, std::vector<Vector4f>& outPixels)
{
    outPixels.assign(static_cast<size_t>(size) * size, Vector4f(0.0f, 0.0f, 0.0f, 1.0f));
    constexpr unsigned BrdfSamples = 64;
    for (unsigned y = 0; y < size; ++y)
    {
        const float roughness = (std::max)(0.02f, (static_cast<float>(y) + 0.5f) / static_cast<float>(size));
        const float a = roughness * roughness;
        const float a2 = a * a;
        for (unsigned x = 0; x < size; ++x)
        {
            const float ndotv = (std::max)(0.001f, (static_cast<float>(x) + 0.5f) / static_cast<float>(size));
            const Vector3f V(std::sqrt((std::max)(0.0f, 1.0f - ndotv * ndotv)), 0.0f, ndotv);

            float A = 0.0f;
            float B = 0.0f;
            float C = 0.0f;
            for (unsigned i = 0; i < BrdfSamples; ++i)
            {
                const float u1 = static_cast<float>(i) / static_cast<float>(BrdfSamples);
                const float u2 = RadicalInverse(i);

                // GGX Split-Sum integration.
                const float phi = 2.0f * Mathf::PI * u1;
                const float cosTheta = std::sqrt((1.0f - u2) / (1.0f + (a2 - 1.0f) * u2));
                const float sinTheta = std::sqrt((std::max)(0.0f, 1.0f - cosTheta * cosTheta));
                const Vector3f H(std::cos(phi) * sinTheta, std::sin(phi) * sinTheta, cosTheta);
                const float vdh = (std::max)(0.0f, V.Dot(H));
                const Vector3f L = H * (2.0f * vdh) - V;
                if (L.z > 0.0f)
                {
                    const float G = GeometrySmithIbl(ndotv, L.z, roughness);
                    const float GVis = (G * vdh) / ((std::max)(1e-5f, cosTheta * ndotv));
                    const float Fc = std::pow(1.0f - vdh, 5.0f);
                    A += (1.0f - Fc) * GVis;
                    B += Fc * GVis;
                }

                // Charlie sheen uniform hemisphere integration (Estevez & Kulla 2017).
                const float cCos = u2;
                const float cSin = std::sqrt((std::max)(0.0f, 1.0f - cCos * cCos));
                const Vector3f sL(std::cos(phi) * cSin, std::sin(phi) * cSin, cCos);
                Vector3f sH = V + sL;
                const float sHLen = sH.Length();
                if (sHLen > 1e-5f)
                {
                    sH *= 1.0f / sHLen;
                    const float D = CharlieD((std::max)(0.0f, sH.z), roughness);
                    const float Vis = CharlieVisibility(ndotv, sL.z, roughness);
                    // PDF of uniform hemisphere is 1 / (2*pi).
                    C += D * Vis * sL.z * (2.0f * Mathf::PI);
                }
            }
            const float invN = 1.0f / static_cast<float>(BrdfSamples);
            outPixels[static_cast<size_t>(y) * size + x] = Vector4f(
                std::clamp(A * invN, 0.0f, 1.0f),
                std::clamp(B * invN, 0.0f, 1.0f),
                std::clamp(C * invN, 0.0f, 1.0f),
                1.0f);
        }
    }
}

bool StudioEnvironment::EnsureBrdfLut(std::string& error)
{
    if (brdfLut_)
        return true;
    GA_STARTUP_SCOPE("studio_env.brdf_lut", "render");
    constexpr unsigned LutSize = 128;
    std::vector<Vector4f> table;
    GenerateBrdfLutTable(LutSize, table);
    std::vector<uint16_t> halfPixels(table.size() * 4u);
    for (size_t i = 0; i < table.size(); ++i)
    {
        halfPixels[i * 4 + 0] = FloatToHalfCpu(table[i].x);
        halfPixels[i * 4 + 1] = FloatToHalfCpu(table[i].y);
        halfPixels[i * 4 + 2] = FloatToHalfCpu(table[i].z);
        halfPixels[i * 4 + 3] = FloatToHalfCpu(1.0f);
    }
    Texture::Desc desc{};
    desc.nWidth = LutSize;
    desc.nHeight = LutSize;
    desc.nDepth = 1;
    desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_A16B16G16R16F;
    desc.nUsage = Surface::USAGE_DEFAULT;
    const uint rowPitch = LutSize * 8u;
    Texture::InitialData initial{halfPixels.data(), static_cast<size_t>(rowPitch) * LutSize, rowPitch};
    brdfLut_ = GRenderDevice->CreateTexture2D(desc, initial);
    if (!brdfLut_)
    {
        error = "Could not create the Split-Sum BRDF LUT.";
        return false;
    }
    return true;
}

bool StudioEnvironment::Create(const EnvironmentSettings& settings, std::string& error)
{
    error.clear();
    if (!GRenderDevice || GRenderDevice->GetDeviceGeneration() == 0)
    {
        error = "Render device is missing for the studio environment.";
        return false;
    }
    DiffuseShProjection diffuse;
    auto radiance = CreateRadianceCube(diffuse, settings);
    if (!radiance)
    {
        error = "Could not create the studio environment cubemap.";
        return false;
    }
    if (!EnsureBrdfLut(error))
        return false;
    radiance_ = std::move(radiance);
    diffuseCoefficients_ = diffuse.ConvolveLambert();
    return true;
}

bool StudioEnvironment::CreateFromHdr(const std::filesystem::path& hdrPath, std::string& error,
    const std::filesystem::path& diffusePath, float diffuseGain, float radianceGain)
{
    error.clear();
    if (!GRenderDevice || GRenderDevice->GetDeviceGeneration() == 0)
    {
        error = "Render device is missing for the HDRI environment.";
        return false;
    }
    const auto load = [&error](const std::filesystem::path& path, EquirectHdrImage& image) {
        int comp = 0;
        std::unique_ptr<float, decltype(&stbi_image_free)> raw(
            stbi_loadf(path.u8string().c_str(), &image.width, &image.height, &comp, 3), stbi_image_free);
        if (!raw || image.width <= 0 || image.height <= 0)
        {
            error = "Failed to load HDR environment map: " + path.u8string();
            return false;
        }
        image.rgb.assign(raw.get(), raw.get() + size_t(image.width) * image.height * 3u);
        return true;
    };
    EquirectHdrImage hdr, diffuseMap;
    const bool separate = !diffusePath.empty() && diffusePath != hdrPath;
    if (!load(hdrPath, hdr) || (separate && !load(diffusePath, diffuseMap))) return false;
    DiffuseShProjection diffuse;
    auto radiance = CreateRadianceCubeFromHdr(diffuse, hdr, separate ? &diffuseMap : nullptr,
        diffuseGain, radianceGain);
    if (!radiance)
    {
        error = "Could not create the HDRI environment cubemap.";
        return false;
    }
    if (!EnsureBrdfLut(error))
        return false;
    radiance_ = std::move(radiance);
    diffuseCoefficients_ = diffuse.ConvolveLambert();
    return true;
}

void StudioEnvironment::Reset()
{
    physicalSky_ = nullptr;
    radiance_.reset();
    brdfLut_.reset();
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
    const auto brdfLut = program.FindShaderResource(ShaderValueType::Texture2D, "BrdfLut");
    const auto lutSampler = program.FindShaderResource(ShaderValueType::Sampler, "LutSampler");
    if ((brdfLut && (!brdfLut_ || !material.SetTexture(brdfLut, brdfLut_.get()))) ||
        (lutSampler && !material.SetSampler(lutSampler, &LutSampler)))
    {
        error = "Could not bind the Split-Sum BRDF LUT or sampler.";
        return false;
    }
    return PhysicalSky::Bind(physicalSky_, brdfLut_.get(), program, view, material, error);
}

} // namespace Aurora
