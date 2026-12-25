#pragma once

#include "IngestTypes.h"

#include <filesystem>
#include <string>
#include <vector>

namespace Aurora::Ingest
{

struct PreparedPreviewMaterial
{
    std::array<float, 4> baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallicFactor = 0.0f;
    float roughnessFactor = 0.6f;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    float alphaCutoff = 0.5f;
    bool alphaMask = false;
    bool doubleSided = false;

    const SourceImage* albedo = nullptr;
    const SourceImage* normal = nullptr;
    const SourceImage* orm = nullptr;
    const SourceImage* height = nullptr;
};

// Renders a 512x512 4-quadrant preview contact sheet (front/side/top/iso45) with scale bar and dimensions HUD.
bool RenderMeshPreviewSheet(const AuroraMeshData& mesh,
    const std::vector<PreparedPreviewMaterial>& materials,
    const std::filesystem::path& outPngPath,
    std::string& error);

// Renders a 512x512 4-quadrant surface material preview sheet (shaded sphere / albedo / normal / height or ORM).
bool RenderSurfacePreviewSheet(const PreparedPreviewMaterial& material,
    const std::array<float, 2>& tileSizeM,
    const std::filesystem::path& outPngPath,
    std::string& error);

} // namespace Aurora::Ingest
