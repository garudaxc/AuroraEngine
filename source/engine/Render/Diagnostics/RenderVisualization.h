#pragma once

#include "Shader/ShaderProgram.h"

#include <cstdint>
#include <string_view>

namespace Aurora
{

enum class RenderVisualizationMode : std::uint8_t
{
    Lit = 0,
    BaseColor = 1,
    WorldNormal = 2,
    Metallic = 3,
    Roughness = 4,
    MaterialAO = 5,
    RTAO = 6,
    CombinedAO = 7,
    Emissive = 8,
    DirectLighting = 9,
    IndirectLighting = 10,
    Shadow = 11,
    WalkableSlope = 12,
    TerrainLod = 13,
    LodHeatmap = 14,
    LightCount = 15,
    CsmLevel = 16,
    CsmBlend = 17,
    Count
};

enum class HdrDisplayMode : std::uint8_t
{
    AcesTonemap = 0,
    SrgbEncodeOnly = 1,
    RawLinear = 2,
};

void RegisterRenderVisualizationCVars();
RenderVisualizationMode GetRenderVisualizationCVar();
void SetRenderVisualizationCVar(RenderVisualizationMode mode);

const char* RenderVisualizationModeName(RenderVisualizationMode mode);
const char* RenderVisualizationModeLabel(RenderVisualizationMode mode);
bool ParseRenderVisualizationMode(std::string_view text, RenderVisualizationMode& out);

HdrDisplayMode GetHdrDisplayMode(RenderVisualizationMode mode);
bool VisualizationUsesSky(RenderVisualizationMode mode);
bool VisualizationUsesBloom(RenderVisualizationMode mode);

class RenderVisualizationReceiver
{
public:
    void Find(const ShaderProgram& program);
    explicit operator bool() const { return static_cast<bool>(mode_); }
    bool Apply(ShaderProgram::Parameters& view, RenderVisualizationMode mode) const;

private:
    ShaderProgram::Parameter mode_;
};

} // namespace Aurora
