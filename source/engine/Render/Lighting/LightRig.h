#pragma once

#include "Math/Vector.h"
#include "Shader/ShaderProgram.h"

#include <array>
#include <cstdint>

namespace Aurora
{

enum class LightType : uint8_t
{
    Directional = 0,
    Point = 1,
    Spot = 2,
    Box = 3,
};

struct AnalyticLight
{
    LightType type = LightType::Directional;
    Vector3f position{0.0f, -1.0f, 1.0f};
    Vector3f directionToLight{0.4f, -0.7f, 0.55f};
    Vector3f color{1.0f, 1.0f, 1.0f};
    float intensity = 0.0f;
    float radius = 0.12f; // Sphere area-light radius for softbox specular normalization.
    float range = 10.0f;
    float innerCos = 0.90f;
    float outerCos = 0.70f;
    Vector3f right = Vector3f::UNIT_X;
    float boxWidth = 1.0f, boxHeight = 1.0f;
    unsigned lightMask = 0xffff, shadowMask = 0xffff;
    float shadowBias = 0.00025f, shadowNormalBias = 1.5f;

    // Position is the emitter on the near face. Bound the entire beam, not just its origin.
    Vector4f BoundingSphere() const;
    Vector4f ShapeAndMask() const;
};

enum class PortraitLightPreset : uint8_t
{
    Rembrandt = 0,
    SoftBeauty = 1,
    DramaticRim = 2,
    OutdoorDaylight = 3,
};

class LightRig
{
public:
    static constexpr size_t MaxLights = 4;

    static LightRig MakePortraitPreset(PortraitLightPreset preset);

    void SetLight(size_t index, const AnalyticLight& light);
    const AnalyticLight& GetLight(size_t index) const { return lights_[index]; }
    AnalyticLight& MutableLight(size_t index) { return lights_[index]; }
    size_t Count() const { return count_; }
    void SetCount(size_t count);

    const AnalyticLight& KeyLight() const { return lights_[0]; }

    // Binds ViewParams_Lights (register b9) if reflected by the shader.
    bool Bind(const ShaderProgram& program, ShaderProgram::Parameters& view) const;

private:
    std::array<AnalyticLight, MaxLights> lights_{};
    size_t count_ = 0;
};

} // namespace Aurora
