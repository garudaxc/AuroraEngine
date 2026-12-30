#include "Core/stdheader.h"
#include "Core/CmdSystem.h"
#include "Render/Diagnostics/RenderVisualization.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace Aurora
{
namespace
{

std::string ToLowerAscii(std::string_view text)
{
    std::string lower(text);
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower;
}

bool ValidateVisualizationCVar(const std::string& value)
{
    RenderVisualizationMode mode{};
    return ParseRenderVisualizationMode(value, mode);
}

struct VisualizationCVars
{
    CVar<std::string> mode{"r.Render.Visualization", "lit", CVarFlags::Engine,
        ValidateVisualizationCVar,
        "Runtime render buffer visualization mode: lit, basecolor, normal, metallic, roughness, "
        "material-ao, rtao, ao, emissive, direct, indirect, shadow, slope, terrain-lod, lod-heatmap, light-count, csm-level, csm-blend."};
};

VisualizationCVars& GetVisualizationCVars()
{
    static VisualizationCVars variables;
    return variables;
}

} // namespace

void RegisterRenderVisualizationCVars()
{
    GetVisualizationCVars();
}

RenderVisualizationMode GetRenderVisualizationCVar()
{
    RenderVisualizationMode mode = RenderVisualizationMode::Lit;
    ParseRenderVisualizationMode(GetVisualizationCVars().mode.Get(), mode);
    return mode;
}

void SetRenderVisualizationCVar(RenderVisualizationMode mode)
{
    GetCommandSystem().SetCVarText("r.Render.Visualization", RenderVisualizationModeName(mode), CVarSource::Code);
}

const char* RenderVisualizationModeName(RenderVisualizationMode mode)
{
    switch (mode)
    {
    case RenderVisualizationMode::Lit: return "lit";
    case RenderVisualizationMode::BaseColor: return "basecolor";
    case RenderVisualizationMode::WorldNormal: return "normal";
    case RenderVisualizationMode::Metallic: return "metallic";
    case RenderVisualizationMode::Roughness: return "roughness";
    case RenderVisualizationMode::MaterialAO: return "material-ao";
    case RenderVisualizationMode::RTAO: return "rtao";
    case RenderVisualizationMode::CombinedAO: return "ao";
    case RenderVisualizationMode::Emissive: return "emissive";
    case RenderVisualizationMode::DirectLighting: return "direct";
    case RenderVisualizationMode::IndirectLighting: return "indirect";
    case RenderVisualizationMode::Shadow: return "shadow";
    case RenderVisualizationMode::WalkableSlope: return "slope";
    case RenderVisualizationMode::TerrainLod: return "terrain-lod";
    case RenderVisualizationMode::LodHeatmap: return "lod-heatmap";
    case RenderVisualizationMode::LightCount: return "light-count";
    case RenderVisualizationMode::CsmLevel: return "csm-level";
    case RenderVisualizationMode::CsmBlend: return "csm-blend";
    default: return "lit";
    }
}

const char* RenderVisualizationModeLabel(RenderVisualizationMode mode)
{
    switch (mode)
    {
    case RenderVisualizationMode::Lit: return "Lit";
    case RenderVisualizationMode::BaseColor: return "Base Color";
    case RenderVisualizationMode::WorldNormal: return "World Normal";
    case RenderVisualizationMode::Metallic: return "Metallic";
    case RenderVisualizationMode::Roughness: return "Roughness";
    case RenderVisualizationMode::MaterialAO: return "Material AO";
    case RenderVisualizationMode::RTAO: return "RTAO";
    case RenderVisualizationMode::CombinedAO: return "Combined AO";
    case RenderVisualizationMode::Emissive: return "Emissive";
    case RenderVisualizationMode::DirectLighting: return "Direct Lighting";
    case RenderVisualizationMode::IndirectLighting: return "Indirect Lighting";
    case RenderVisualizationMode::Shadow: return "Shadow";
    case RenderVisualizationMode::WalkableSlope: return "Walkable Slope";
    case RenderVisualizationMode::TerrainLod: return "Terrain LOD";
    case RenderVisualizationMode::LodHeatmap: return "LOD Heatmap";
    case RenderVisualizationMode::LightCount: return "Light Count";
    case RenderVisualizationMode::CsmLevel: return "CSM Level";
    case RenderVisualizationMode::CsmBlend: return "CSM Blend";
    default: return "Lit";
    }
}

bool ParseRenderVisualizationMode(std::string_view text, RenderVisualizationMode& out)
{
    const std::string lower = ToLowerAscii(text);
    if (lower == "lit" || lower == "final")
    {
        out = RenderVisualizationMode::Lit;
        return true;
    }
    if (lower == "basecolor" || lower == "base-color" || lower == "base_color" || lower == "albedo")
    {
        out = RenderVisualizationMode::BaseColor;
        return true;
    }
    if (lower == "normal" || lower == "world-normal" || lower == "world_normal" || lower == "worldnormal")
    {
        out = RenderVisualizationMode::WorldNormal;
        return true;
    }
    if (lower == "metallic")
    {
        out = RenderVisualizationMode::Metallic;
        return true;
    }
    if (lower == "roughness")
    {
        out = RenderVisualizationMode::Roughness;
        return true;
    }
    if (lower == "material-ao" || lower == "material_ao" || lower == "materialao")
    {
        out = RenderVisualizationMode::MaterialAO;
        return true;
    }
    if (lower == "rtao")
    {
        out = RenderVisualizationMode::RTAO;
        return true;
    }
    if (lower == "ao" || lower == "combined-ao" || lower == "combined_ao" || lower == "combinedao")
    {
        out = RenderVisualizationMode::CombinedAO;
        return true;
    }
    if (lower == "emissive")
    {
        out = RenderVisualizationMode::Emissive;
        return true;
    }
    if (lower == "direct" || lower == "direct-lighting" || lower == "direct_lighting" || lower == "directlighting")
    {
        out = RenderVisualizationMode::DirectLighting;
        return true;
    }
    if (lower == "indirect" || lower == "indirect-lighting" || lower == "indirect_lighting" || lower == "indirectlighting")
    {
        out = RenderVisualizationMode::IndirectLighting;
        return true;
    }
    if (lower == "shadow" || lower == "shadows")
    {
        out = RenderVisualizationMode::Shadow;
        return true;
    }
    if (lower == "slope" || lower == "walkable-slope" || lower == "walkable_slope" || lower == "walkableslope")
    {
        out = RenderVisualizationMode::WalkableSlope;
        return true;
    }
    if (lower == "terrain-lod" || lower == "terrain_lod" || lower == "terrainlod" || lower == "lod")
    {
        out = RenderVisualizationMode::TerrainLod;
        return true;
    }
    if (lower == "csm-level" || lower == "csm_level")
    {
        out = RenderVisualizationMode::CsmLevel;
        return true;
    }
    if (lower == "csm-blend" || lower == "csm_blend")
    {
        out = RenderVisualizationMode::CsmBlend;
        return true;
    }
    if (lower == "light-count" || lower == "light_count")
    {
        out = RenderVisualizationMode::LightCount;
        return true;
    }
    if (lower == "lod-heatmap" || lower == "lod_heatmap" || lower == "lodheatmap")
    {
        out = RenderVisualizationMode::LodHeatmap;
        return true;
    }
    return false;
}

HdrDisplayMode GetHdrDisplayMode(RenderVisualizationMode mode)
{
    switch (mode)
    {
    case RenderVisualizationMode::Lit:
    case RenderVisualizationMode::DirectLighting:
    case RenderVisualizationMode::IndirectLighting:
    case RenderVisualizationMode::Emissive:
        return HdrDisplayMode::AcesTonemap;
    case RenderVisualizationMode::WorldNormal:
        return HdrDisplayMode::RawLinear;
    case RenderVisualizationMode::BaseColor:
    case RenderVisualizationMode::Metallic:
    case RenderVisualizationMode::Roughness:
    case RenderVisualizationMode::MaterialAO:
    case RenderVisualizationMode::RTAO:
    case RenderVisualizationMode::CombinedAO:
    case RenderVisualizationMode::Shadow:
    case RenderVisualizationMode::WalkableSlope:
    case RenderVisualizationMode::TerrainLod:
    case RenderVisualizationMode::CsmLevel:
    case RenderVisualizationMode::CsmBlend:
    case RenderVisualizationMode::LightCount:
    case RenderVisualizationMode::LodHeatmap:
    default:
        return HdrDisplayMode::SrgbEncodeOnly;
    }
}

bool VisualizationUsesSky(RenderVisualizationMode mode)
{
    return mode == RenderVisualizationMode::Lit;
}

bool VisualizationUsesBloom(RenderVisualizationMode mode)
{
    return mode == RenderVisualizationMode::Lit;
}

void RenderVisualizationReceiver::Find(const ShaderProgram& program)
{
    mode_ = program.Find(ShaderScope::View, "RenderVizMode");
}

bool RenderVisualizationReceiver::Apply(ShaderProgram::Parameters& view, RenderVisualizationMode mode) const
{
    if (!mode_)
        return true;
    return view.Set(mode_, static_cast<float>(mode));
}

} // namespace Aurora
