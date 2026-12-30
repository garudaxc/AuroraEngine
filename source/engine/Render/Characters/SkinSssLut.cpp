#include "Core/stdheader.h"
#include "Render/Characters/SkinSssLut.h"
#include "Render/RHI/Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace Aurora
{
namespace
{

// 6-Gaussian skin diffusion profile R(r) (d'Eon & Luebke / Jimenez, r in mm).
struct GaussianTerm
{
    float variance;
    float weightR, weightG, weightB;
};

constexpr std::array<GaussianTerm, 6> SkinProfile = {{
    {0.0064f, 0.233f, 0.455f, 0.649f},
    {0.0484f, 0.100f, 0.336f, 0.344f},
    {0.1870f, 0.118f, 0.198f, 0.000f},
    {0.5670f, 0.113f, 0.007f, 0.007f},
    {1.9900f, 0.358f, 0.004f, 0.000f},
    {7.4100f, 0.078f, 0.000f, 0.000f},
}};

Vector3f EvalDiffusionProfile(float rMm)
{
    const float r2 = rMm * rMm;
    Vector3f sum(0.0f, 0.0f, 0.0f);
    for (const auto& g : SkinProfile)
    {
        const float factor = (1.0f / (2.0f * Mathf::PI * g.variance)) *
            std::exp(-r2 / (2.0f * g.variance));
        sum.x += g.weightR * factor;
        sum.y += g.weightG * factor;
        sum.z += g.weightB * factor;
    }
    return sum;
}

uint16_t FloatToHalf(float value)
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

} // namespace

void SkinSssLut::GenerateTable(unsigned size, std::vector<Vector4f>& outPixels)
{
    outPixels.assign(static_cast<size_t>(size) * size, Vector4f(0.0f, 0.0f, 0.0f, 1.0f));
    constexpr int Steps = 180;
    const float TwoPi = 2.0f * Mathf::PI;
    const float dPhi = TwoPi / static_cast<float>(Steps);

    for (unsigned y = 0; y < size; ++y)
    {
        // Curvature ranges from nearly flat (0.004 / mm -> radius 250 mm) to sharp ear/nose edge (0.28 / mm -> ~3.5 mm).
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(size);
        const float curvature = 0.004f + v * 0.28f;
        const float radiusMm = 1.0f / curvature;

        for (unsigned x = 0; x < size; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(size);
            const float ndotl = std::clamp(u * 2.0f - 1.0f, -1.0f, 1.0f);
            const float theta = std::acos(ndotl);

            Vector3f num(0.0f, 0.0f, 0.0f);
            Vector3f den(0.0f, 0.0f, 0.0f);
            for (int i = 0; i < Steps; ++i)
            {
                const float phi = -Mathf::PI + (static_cast<float>(i) + 0.5f) * dPhi;
                const float distMm = 2.0f * radiusMm * std::sin(std::abs(phi) * 0.5f);
                const Vector3f weight = EvalDiffusionProfile(distMm) * dPhi;
                const float cosAngle = (std::max)(0.0f, std::cos(theta + phi));
                num += weight * cosAngle;
                den += weight;
            }
            const float r = den.x > 1e-6f ? std::clamp(num.x / den.x, 0.0f, 1.0f) : (std::max)(0.0f, ndotl);
            const float g = den.y > 1e-6f ? std::clamp(num.y / den.y, 0.0f, 1.0f) : (std::max)(0.0f, ndotl);
            const float b = den.z > 1e-6f ? std::clamp(num.z / den.z, 0.0f, 1.0f) : (std::max)(0.0f, ndotl);
            // Shadow penumbra warmth peaking just across the terminator.
            const float penumbra = std::exp(-std::pow((ndotl + 0.06f) * 3.2f, 2.0f)) * std::clamp(v * 1.4f, 0.15f, 1.0f);
            outPixels[static_cast<size_t>(y) * size + x] = Vector4f(r, g, b, penumbra);
        }
    }
}

bool SkinSssLut::Create(std::string& error)
{
    error.clear();
    if (!GRenderDevice || GRenderDevice->GetDeviceGeneration() == 0)
    {
        error = "Render device is missing for SkinSssLut.";
        return false;
    }
    std::vector<Vector4f> table;
    GenerateTable(DefaultSize, table);
    std::vector<uint16_t> halfPixels(table.size() * 4u);
    for (size_t i = 0; i < table.size(); ++i)
    {
        halfPixels[i * 4 + 0] = FloatToHalf(table[i].x);
        halfPixels[i * 4 + 1] = FloatToHalf(table[i].y);
        halfPixels[i * 4 + 2] = FloatToHalf(table[i].z);
        halfPixels[i * 4 + 3] = FloatToHalf(table[i].w);
    }

    Texture::Desc desc{};
    desc.nWidth = DefaultSize;
    desc.nHeight = DefaultSize;
    desc.nDepth = 1;
    desc.nMipLevels = 1;
    desc.nFormat = Surface::FMT_A16B16G16R16F;
    desc.nUsage = Surface::USAGE_DEFAULT;
    const uint rowPitch = DefaultSize * 8u;
    Texture::InitialData initial{halfPixels.data(), static_cast<size_t>(rowPitch) * DefaultSize, rowPitch};
    lut_ = GRenderDevice->CreateTexture2D(desc, initial);
    if (!lut_)
    {
        error = "Could not create the Pre-Integrated Skin SSS LUT.";
        return false;
    }
    return true;
}

void SkinSssLut::Reset()
{
    lut_.reset();
}

} // namespace Aurora
