#pragma once

#include "tinygltf/json.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Aurora
{

struct AssetMaterialSlot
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

    std::string albedoTex;
    std::string normalTex;
    std::string ormTex;
    std::string emissiveTex;
    std::string heightTex;
    std::uint64_t estimatedVramBytes = 0;
};

struct AssetLodInfo
{
    std::uint32_t level = 0;
    std::uint32_t triangles = 0;
    float screenSize = 1.0f;
};

struct AssetMetrics
{
    std::array<float, 3> dimensionsM{0.0f, 0.0f, 0.0f};
    float footprintRadiusM = 0.0f;
    float bottomOpenRatio = 0.0f;
    std::array<float, 2> recommendedSinkM{0.0f, 0.0f};
    float maxSlopeDeg = 45.0f;
    bool alignToNormal = false;
    std::array<float, 3> averageAlbedoLinear{0.5f, 0.5f, 0.5f};
    float averageRoughness = 0.5f;
};

struct AssetColliderInfo
{
    std::string file;
    std::string kind; // convex_hull | capsule | box
    std::uint32_t vertexCount = 0;
};

struct AssetCatalogEntry
{
    int schemaVersion = 1;
    std::string id;
    std::string displayName;
    std::string sourceKind;
    std::string sourceHash;
    std::string category;
    std::string subcategory;
    std::vector<std::string> biomeTags;
    std::vector<std::string> tags;
    std::string scaleClass; // hero_landmark | medium_prop | micro_scatter | surface
    AssetMetrics metrics;

    std::string meshFile;
    std::vector<AssetLodInfo> lods;
    AssetColliderInfo collider;
    std::vector<AssetMaterialSlot> materials;
    std::string previewContactSheet;
    std::vector<std::string> previewViews;
    std::array<float, 2> physicalTileSizeM{0.0f, 0.0f};

    // Runtime-resolved absolute paths (not written verbatim to catalog.json).
    std::filesystem::path assetDir;
    std::filesystem::path manifestPath;
    std::uint64_t estimatedVramBytes = 0;

    float MaxDimensionM() const;
    std::uint32_t Lod0Triangles() const;
    std::filesystem::path ResolveAssetFile(std::string_view relativeOrAbsolute) const;
};

struct AssetSearchQuery
{
    std::string query;
    std::string category;
    std::string subcategory;
    std::string biome;
    std::vector<std::string> tags;
    std::optional<float> minSizeM;
    std::optional<float> maxSizeM;
    std::string scaleClass;
    std::optional<std::uint32_t> maxLod0Tris;
    std::string shadingModel;
    std::size_t offset = 0;
    std::size_t limit = 16;
};

struct AssetSearchResult
{
    std::size_t total = 0;
    std::size_t offset = 0;
    std::vector<const AssetCatalogEntry*> items;
};

struct AssetPaletteRequest
{
    std::string biome;
    std::string theme;
    std::string mood; // overcast | golden | arid | neutral
    std::optional<std::array<float, 2>> targetAlbedoRange;
    std::size_t terrainSurfaces = 2;
    std::size_t heroTrees = 2;
    std::size_t shrubs = 2;
    std::size_t largeRocks = 2;
    std::size_t mediumRocks = 2;
    std::size_t smallDebris = 2;
};

struct AssetCatalogReloadStats
{
    std::size_t mountedLibraries = 0;
    std::size_t totalAssets = 0;
    std::size_t added = 0;
    std::size_t updated = 0;
    std::size_t removed = 0;
};

class AssetCatalog
{
public:
    static AssetCatalog& Global();

    // Mutations and borrowed views (including FindById and Search) belong to
    // the owner thread. Borrowed entries are valid only until the next mutation.
    bool MountLibrary(const std::filesystem::path& libraryRoot, std::string& error);
    void MountFromEnvironment();
    bool Reload(AssetCatalogReloadStats& stats, std::string& error);
    void Clear();

    const std::vector<std::filesystem::path>& MountedLibraries() const { return libraries_; }
    std::size_t AssetCount() const { return entries_.size(); }
    const AssetCatalogEntry* FindById(std::string_view id) const;

    // Worker-safe: the returned copy remains valid across catalog changes.
    bool CopyById(std::string_view id, AssetCatalogEntry& outEntry) const;
    bool Resolve(std::string_view idOrUriOrPath, AssetCatalogEntry& outEntry, std::string& error) const;

    nlohmann::json Summary(std::string_view biomeFilter = {}) const;
    AssetSearchResult Search(const AssetSearchQuery& query) const;
    nlohmann::json RecommendPalette(const AssetPaletteRequest& req) const;

    static bool ParseAssetManifestJson(const nlohmann::json& doc, const std::filesystem::path& assetDir,
        const std::filesystem::path& manifestPath, AssetCatalogEntry& outEntry, std::string& error);
    static bool LoadAssetManifest(const std::filesystem::path& assetJsonPath, AssetCatalogEntry& outEntry, std::string& error);
    static nlohmann::json SerializeAssetManifest(const AssetCatalogEntry& entry);
    static bool SaveAssetManifest(const std::filesystem::path& assetJsonPath, const AssetCatalogEntry& entry, std::string& error);
    static bool SaveCatalog(const std::filesystem::path& catalogPath, const std::vector<AssetCatalogEntry>& entries, std::string& error);

    static nlohmann::json EntryToSummaryJson(const AssetCatalogEntry& entry);
    static nlohmann::json EntryToDetailJson(const AssetCatalogEntry& entry);
    static std::array<float, 3> LinearRgbToLab(const std::array<float, 3>& rgb);
    static float DeltaE76(const std::array<float, 3>& labA, const std::array<float, 3>& labB);

private:
    bool LoadLibraryEntries(const std::filesystem::path& libraryRoot,
        std::map<std::string, AssetCatalogEntry>& outEntries, std::string& error) const;

    std::vector<std::filesystem::path> libraries_;
    mutable std::shared_mutex entriesMutex_;
    std::map<std::string, AssetCatalogEntry> entries_;
};

} // namespace Aurora
