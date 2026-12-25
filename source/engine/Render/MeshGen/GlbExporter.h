#pragma once

#include "Render/MeshGen/MeshGenTypes.h"
#include "Render/MeshGen/ProceduralMaterial.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aurora::MeshGen
{

struct BakedTextureImage
{
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba; // Straight RGBA8 row-major top-to-bottom
};

struct BakedMaterialImages
{
    std::optional<BakedTextureImage> baseColorSrgb;     // sRGB RGBA8
    std::optional<BakedTextureImage> normalUnorm;       // Linear [0,1] glTF tangent-space normal RGBA8
    std::optional<BakedTextureImage> metallicRoughness; // Linear G=roughness, B=metallic RGBA8
    std::optional<BakedTextureImage> occlusion;         // Linear R=ao RGBA8
    std::optional<BakedTextureImage> emissiveSrgb;      // sRGB RGBA8
};

// Encodes an RGBA8 image into a valid PNG byte stream using repository zlib.
bool EncodeRgba8Png(int width, int height, const std::uint8_t* rgba,
    std::vector<std::uint8_t>& outPng, std::string& error);

// Exports a ProceduralModelData (plus optional material factors and baked PNG textures)
// to a glTF 2.0 binary (.glb) file. Applies exact inverse transform of GltfStaticScene:
// Aurora (x, y, z) -> glTF (x, z, -y), tangent (tx, ty, tz, w) -> (tx, tz, -ty, w),
// and uv (u, v) -> (u, 1 - v).
bool ExportProceduralGlb(const std::filesystem::path& outputPath,
    const ProceduralModelData& model,
    const ProceduralMaterialSet* materials,
    const std::unordered_map<std::string, BakedMaterialImages>* bakedImages,
    std::string& error);

} // namespace Aurora::MeshGen
