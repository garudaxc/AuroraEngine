#include "Core/stdheader.h"
#include "Render/Lighting/DiffuseSphericalHarmonics.h"

#include <cmath>

namespace Aurora
{

double DiffuseShProjection::CubeTexelSolidAngle(unsigned x, unsigned y, unsigned edge)
{
    const double scale = 2.0 / edge;
    const double u0 = x * scale - 1.0;
    const double v0 = y * scale - 1.0;
    const double u1 = (x + 1) * scale - 1.0;
    const double v1 = (y + 1) * scale - 1.0;
    const auto area = [](double u, double v) { return std::atan2(u * v, std::sqrt(1.0 + u * u + v * v)); };
    return area(u1, v1) - area(u0, v1) - area(u1, v0) + area(u0, v0);
}

void DiffuseShProjection::AddSample(const Vector3f& unitDirection, const Vector3f& radiance, double solidAngle)
{
    const double x = unitDirection.x;
    const double y = unitDirection.y;
    const double z = unitDirection.z;
    // Match SampleDiffuseEnvironment in environment.hlsli (Ramamoorthi and Hanrahan, Eq. 3).
    const double basis[] = {
        0.282094791774,
        0.488602511903 * y, 0.488602511903 * z, 0.488602511903 * x,
        1.092548430592 * x * y, 1.092548430592 * y * z, 0.315391565253 * (3.0 * z * z - 1.0),
        1.092548430592 * x * z, 0.546274215296 * (x * x - y * y)
    };
    for (size_t i = 0; i < radiance_.size(); ++i)
    {
        const double weight = basis[i] * solidAngle;
        radiance_[i][0] += radiance.x * weight;
        radiance_[i][1] += radiance.y * weight;
        radiance_[i][2] += radiance.z * weight;
    }
}

DiffuseShProjection::Coefficients DiffuseShProjection::ConvolveLambert() const
{
    // The clamped cosine convolution is diagonal in SH. Divide its gains by pi for E/pi.
    constexpr double gain[] = {1.0, 2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0, 0.25, 0.25, 0.25, 0.25, 0.25};
    Coefficients result;
    for (size_t i = 0; i < result.size(); ++i)
    {
        result[i] = Vector3f(static_cast<float>(radiance_[i][0] * gain[i]),
            static_cast<float>(radiance_[i][1] * gain[i]), static_cast<float>(radiance_[i][2] * gain[i]));
    }
    return result;
}

} // namespace Aurora
