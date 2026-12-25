#pragma once

#include "Resource/AssetCatalog.h"
#include "Resource/AuroraMesh.h"
#include "Resource/GltfStaticScene.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Aurora::Ingest
{

enum class PivotMode
{
    BottomCenter = 0,
    Center,
    Preserve,
};

enum class NormalConvention
{
    Auto = 0,
    OpenGL,
    DirectX,
};

enum class CompressionProfile
{
    Bc7 = 0, // BC7 for Albedo & ORM, BC5 for Normal, BC4 for Height
    Bc1,     // BC1 for opaque Albedo & ORM (BC7 fallback if alpha mask), BC5 for Normal, BC4 for Height
};

enum class TextureEncoderBackend
{
    Builtin = 0,
    External,
};

struct IngestOptions
{
    std::filesystem::path sourcePath;
    std::filesystem::path libraryRoot;

    // Optional metadata overrides (when ingesting a single asset).
    std::string idOverride;
    std::string displayNameOverride;
    std::string categoryOverride;
    std::string subcategoryOverride;
    std::vector<std::string> biomeTags;
    std::vector<std::string> tags;

    std::uint32_t maxTextureSize = 2048u;
    PivotMode pivotMode = PivotMode::BottomCenter;
    NormalConvention normalConvention = NormalConvention::Auto;
    CompressionProfile compression = CompressionProfile::Bc7;
    TextureEncoderBackend encoder = TextureEncoderBackend::Builtin;
    std::filesystem::path externalEncoderPath;

    std::vector<float> lodRatios{1.0f, 0.40f, 0.15f, 0.04f};
    std::vector<float> lodScreenThresholds{1.0f, 0.25f, 0.10f, 0.03f};
    std::uint32_t minLodTriangles = 48u;
    std::uint32_t maxHullVertices = 64u;
    std::uint32_t workerThreads = 0u; // 0 = auto
    bool forceRebuild = false;
    bool skipPreview = false;
};

struct SourceImage
{
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;

    bool IsValid() const
    {
        return width > 0 && height > 0 &&
            rgba.size() == static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
    }
};

struct SourceMaterial
{
    std::string slot = "default";
    std::string shadingModel = "standard_pbr";
    std::string alphaMode = "opaque"; // opaque | mask | blend
    float alphaCutoff = 0.5f;
    bool doubleSided = false;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    std::array<float, 4> baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallicFactor = 1.0f;
    float roughnessFactor = 1.0f;
    std::array<float, 3> emissiveFactor{0.0f, 0.0f, 0.0f};

    bool normalIsDirectX = false;
    bool roughnessIsGloss = false;

    SourceImage albedo;
    SourceImage opacity;
    SourceImage normal;
    SourceImage orm;       // Pre-packed R=AO, G=Roughness, B=Metallic (e.g. glTF metallicRoughness)
    SourceImage ao;        // Standalone AO (R channel)
    SourceImage roughness; // Standalone Roughness (R channel)
    SourceImage metallic;  // Standalone Metallic (R channel)
    SourceImage emissive;
    SourceImage height;
};

struct SourceSubMesh
{
    std::uint32_t firstIndex = 0;
    std::uint32_t indexCount = 0;
    std::uint32_t materialSlot = 0;
};

struct SourceMeshLod
{
    std::vector<GltfStaticVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<SourceSubMesh> subMeshes;
};

struct SourceAsset
{
    std::string id;
    std::string displayName;
    std::string sourceKind; // glb | gltf | fbx | surface_material
    std::string sourceHash;
    std::string category;
    std::string subcategory;
    std::vector<std::string> biomeTags;
    std::vector<std::string> tags;
    std::array<float, 2> physicalTileSizeM{2.0f, 2.0f};
    bool isSurfaceMaterial = false;
    bool hasCustomDoubleSided = false;
    bool customDoubleSided = false;
    std::optional<std::string> customShadingModel;

    // 1 entry = single mesh (generate LOD1..3); >1 entries = authored LOD chain.
    std::vector<SourceMeshLod> lods;
    std::vector<SourceMaterial> materials;
};

struct ColliderProxy
{
    std::string kind = "box"; // convex_hull | capsule | box
    std::vector<std::array<float, 3>> hullVertices;
    std::vector<std::uint32_t> hullIndices;
    std::array<float, 3> boxMin{0.0f, 0.0f, 0.0f};
    std::array<float, 3> boxMax{0.0f, 0.0f, 0.0f};
    float capsuleRadius = 0.0f;
    float capsuleHeight = 0.0f;
    std::array<float, 3> capsuleBase{0.0f, 0.0f, 0.0f};
};

struct AssetIngestResult
{
    std::string id;
    std::string sourceKind;
    std::string category;
    bool skipped = false;
    std::filesystem::path outputDir;
    std::filesystem::path previewSheetPath;
    std::vector<std::uint32_t> lodTriangles;
    std::uint64_t rawRgba8VramBytes = 0;
    std::uint64_t compressedVramBytes = 0;
    double elapsedMs = 0.0;
    std::vector<std::string> warnings;
};

struct BatchIngestReport
{
    std::filesystem::path libraryRoot;
    std::size_t ingested = 0;
    std::size_t skipped = 0;
    std::size_t failed = 0;
    std::vector<AssetIngestResult> items;
    std::vector<std::string> errors;
};

} // namespace Aurora::Ingest
