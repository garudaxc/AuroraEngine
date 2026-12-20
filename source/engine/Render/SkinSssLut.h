#pragma once

#include "Math/Vector.h"
#include "Resource/Texture.h"

#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

class SkinSssLut
{
public:
    static constexpr unsigned DefaultSize = 256;

    bool Create(std::string& error);
    void Reset();
    Texture* Lut() const { return lut_.get(); }

    // Pure CPU generator: X = N·L * 0.5 + 0.5, Y = curvature in [0, 1].
    // RGB = pre-integrated scattered diffuse, A = shadow penumbra warmth factor.
    static void GenerateTable(unsigned size, std::vector<Vector4f>& outPixels);

private:
    std::unique_ptr<Texture> lut_;
};

} // namespace Aurora
