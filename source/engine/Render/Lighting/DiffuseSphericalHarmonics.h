#pragma once

#include "Math/Vector.h"

#include <array>

namespace Aurora
{

// Real SH bands l=0..2, indexed by l*(l+1)+m, with an independent RGB value per basis.
class DiffuseShProjection
{
public:
    static constexpr unsigned CoefficientCount = 9;
    using Coefficients = std::array<Vector3f, CoefficientCount>;

    static double CubeTexelSolidAngle(unsigned x, unsigned y, unsigned edge);
    void AddSample(const Vector3f& unitDirection, const Vector3f& radiance, double solidAngle);
    // Coefficients of Lambert irradiance divided by pi.
    Coefficients ConvolveLambert() const;

private:
    std::array<std::array<double, 3>, CoefficientCount> radiance_{};
};

} // namespace Aurora
