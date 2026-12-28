#pragma once

namespace DigitalHuman
{
class PortraitStudio;
class DigitalHumanMaterialComponent;

class DigitalHumanUi
{
public:
    // Called after EnableGui and before the Vulkan font atlas is built.
    void Initialize(float viewportWidth);
    void Draw(const PortraitStudio& studio, DigitalHumanMaterialComponent& mat, float fps, bool& hideUi);

private:
    bool compact_ = false;
    bool narrow_ = false;
    float manualRange_ = 1.0f;
    int manualShot_ = 0;
};
} // namespace DigitalHuman
