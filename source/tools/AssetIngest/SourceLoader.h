#pragma once

#include "IngestTypes.h"

#include <filesystem>
#include <string>
#include <vector>

namespace Aurora::Ingest
{

// Sanitizes a free-form stem/name into a lowercase catalog asset id [a-z0-9_].
std::string SanitizeAssetId(const std::string& raw);

// Computes deterministic "sha256:<64-hex>" digest over one or more files.
std::string ComputeFilesSha256(const std::vector<std::filesystem::path>& files);

// Decodes an image file (PNG/JPG/TGA/BMP/etc.) into RGBA8 via stb_image.
bool LoadImageFileRgba8(const std::filesystem::path& path, SourceImage& outImage, std::string& error);

// Loads a single source asset (.glb/.gltf file, .fbx file, asset directory containing model+textures,
// or a pure scanned surface_material texture directory).
bool LoadSourceAsset(const std::filesystem::path& path, const IngestOptions& options,
    SourceAsset& outAsset, std::vector<std::string>& warnings, std::string& error);

// Discovers all ingestible source asset paths (files or self-contained folders) under rootPath.
std::vector<std::filesystem::path> DiscoverSourceAssets(const std::filesystem::path& rootPath);

} // namespace Aurora::Ingest
