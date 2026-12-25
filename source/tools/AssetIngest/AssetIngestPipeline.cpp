#include "AssetIngestPipeline.h"

#include "GeometryProcessor.h"
#include "PreviewRenderer.h"
#include "SourceLoader.h"
#include "TextureCompressor.h"

#include <chrono>
#include <map>

namespace Aurora::Ingest
{
namespace
{

namespace fs = std::filesystem;

bool CanSkipUnchangedAsset(const fs::path& assetDir, const std::string& sourceHash,
    bool requirePreview, AssetCatalogEntry& outExisting)
{
    std::error_code ec;
    const fs::path manifestPath = assetDir / "asset.json";
    if (!fs::exists(manifestPath, ec) || !fs::is_regular_file(manifestPath, ec))
        return false;
    std::string err;
    if (!AssetCatalog::LoadAssetManifest(manifestPath, outExisting, err))
        return false;
    if (outExisting.sourceHash.empty() || outExisting.sourceHash != sourceHash)
        return false;

    if (!outExisting.meshFile.empty())
    {
        if (!fs::exists(outExisting.ResolveAssetFile(outExisting.meshFile), ec))
            return false;
    }
    if (requirePreview)
    {
        if (outExisting.previewContactSheet.empty() ||
            !fs::exists(outExisting.ResolveAssetFile(outExisting.previewContactSheet), ec))
            return false;
    }
    for (const auto& mat : outExisting.materials)
    {
        for (const auto* tex : {&mat.albedoTex, &mat.normalTex, &mat.ormTex, &mat.emissiveTex, &mat.heightTex})
        {
            if (!tex->empty() && !fs::exists(outExisting.ResolveAssetFile(*tex), ec))
                return false;
        }
    }
    return true;
}

std::string InferScaleClass(const AssetCatalogEntry& entry)
{
    if (entry.category == "surface_material")
        return "surface";
    const float maxDim = entry.MaxDimensionM();
    if (maxDim >= 5.0f)
        return "hero_landmark";
    if (maxDim >= 0.5f)
        return "medium_prop";
    return "micro_scatter";
}

} // namespace

bool IngestSingleAsset(const fs::path& sourcePath, const IngestOptions& options,
    AssetCatalogEntry& outEntry, AssetIngestResult& outResult, std::string& error)
{
    error.clear();
    outEntry = {};
    outResult = {};
    const auto tStart = std::chrono::steady_clock::now();

    SourceAsset source;
    if (!LoadSourceAsset(sourcePath, options, source, outResult.warnings, error))
        return false;

    outResult.id = source.id;
    outResult.sourceKind = source.sourceKind;
    outResult.category = source.category;
    const fs::path assetDir = options.libraryRoot / "assets" / source.id;
    outResult.outputDir = assetDir;

    if (!options.forceRebuild)
    {
        AssetCatalogEntry existing;
        if (CanSkipUnchangedAsset(assetDir, source.sourceHash, !options.skipPreview, existing))
        {
            outEntry = std::move(existing);
            outResult.skipped = true;
            if (!outEntry.previewContactSheet.empty())
                outResult.previewSheetPath = outEntry.ResolveAssetFile(outEntry.previewContactSheet);
            for (const auto& l : outEntry.lods)
                outResult.lodTriangles.push_back(l.triangles);
            outResult.compressedVramBytes = outEntry.estimatedVramBytes;
            const auto tEnd = std::chrono::steady_clock::now();
            outResult.elapsedMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();
            return true;
        }
    }

    std::error_code ec;
    fs::create_directories(assetDir / "textures", ec);

    AssetCatalogEntry entry;
    entry.schemaVersion = 1;
    entry.id = source.id;
    entry.displayName = source.displayName;
    entry.sourceKind = source.sourceKind;
    entry.sourceHash = source.sourceHash;
    entry.category = source.category;
    entry.subcategory = source.subcategory;
    entry.biomeTags = source.biomeTags;
    entry.tags = source.tags;
    entry.assetDir = assetDir;
    entry.manifestPath = assetDir / "asset.json";

    GeometryProcessOutput geom;
    if (source.isSurfaceMaterial)
    {
        entry.physicalTileSizeM = source.physicalTileSizeM;
        entry.metrics.dimensionsM = {source.physicalTileSizeM[0], source.physicalTileSizeM[1], 0.05f};
        entry.metrics.footprintRadiusM = 0.5f * (std::max)(source.physicalTileSizeM[0], source.physicalTileSizeM[1]);
    }
    else
    {
        if (!ProcessSourceGeometry(source, options, geom, error))
            return false;
        outResult.warnings.insert(outResult.warnings.end(), geom.warnings.begin(), geom.warnings.end());

        if (!WriteAuroraMeshFile(assetDir / "model.mesh", geom.meshData, error))
            return false;
        if (!SaveColliderJson(assetDir / "collider.json", geom.collider, error))
            return false;

        entry.meshFile = "model.mesh";
        entry.lods = std::move(geom.lodInfos);
        entry.metrics = geom.metrics;
        entry.collider.file = "collider.json";
        entry.collider.kind = geom.collider.kind;
        entry.collider.vertexCount = static_cast<std::uint32_t>(geom.collider.hullVertices.size());

        for (const auto& l : entry.lods)
            outResult.lodTriangles.push_back(l.triangles);
    }

    // Process and compress all PBR material texture slots.
    struct PreviewTexOwner
    {
        SourceImage albedo;
        SourceImage normal;
        SourceImage orm;
        SourceImage height;
    };
    std::vector<PreviewTexOwner> previewOwners(source.materials.size());
    std::vector<PreparedPreviewMaterial> previewMaterials(source.materials.size());

    double accumR = 0.0, accumG = 0.0, accumB = 0.0, accumRough = 0.0;
    std::size_t metricSlots = 0;
    std::uint64_t totalRawBytes = 0;
    std::uint64_t totalCompBytes = 0;

    for (std::size_t matIdx = 0; matIdx < source.materials.size(); ++matIdx)
    {
        const SourceMaterial& sm = source.materials[matIdx];
        AssetMaterialSlot outSlot;
        outSlot.slot = sm.slot.empty() ? ("mat_" + std::to_string(matIdx)) : sm.slot;
        outSlot.shadingModel = sm.shadingModel;
        outSlot.alphaMode = sm.alphaMode;
        outSlot.alphaCutoff = sm.alphaCutoff;
        outSlot.doubleSided = sm.doubleSided;
        outSlot.normalScale = sm.normalScale;
        outSlot.occlusionStrength = sm.occlusionStrength;
        outSlot.baseColorFactor = sm.baseColorFactor;
        outSlot.metallicFactor = sm.metallicFactor;
        outSlot.roughnessFactor = sm.roughnessFactor;
        outSlot.emissiveFactor = sm.emissiveFactor;

        const std::string prefix = "textures/" + outSlot.slot + "_";
        bool hasNonOpaqueAlpha = false;
        SourceImage albedoImg = BuildAlbedoWithOpacity(sm, options.maxTextureSize, hasNonOpaqueAlpha);
        const bool alphaMask = (sm.alphaMode == "mask") || (sm.alphaMode == "blend") || hasNonOpaqueAlpha;
        if (hasNonOpaqueAlpha && outSlot.alphaMode == "opaque")
            outSlot.alphaMode = "mask";

        SourceImage normalImg = BuildStandardNormalImage(sm, options.normalConvention, options.maxTextureSize);
        SourceImage ormImg = BuildPackedOrmImage(sm, options.maxTextureSize);
        SourceImage emissiveImg = sm.emissive.IsValid()
            ? FitAndAlignImage(sm.emissive, options.maxTextureSize, true, false)
            : SourceImage{};
        SourceImage heightImg = sm.height.IsValid()
            ? FitAndAlignImage(sm.height, options.maxTextureSize, false, false)
            : SourceImage{};

        std::array<float, 3> slotAlbedo{};
        float slotRough = 0.5f;
        ComputeMaterialColorMetrics(sm, albedoImg.IsValid() ? &albedoImg : nullptr,
            ormImg.IsValid() ? &ormImg : nullptr, slotAlbedo, slotRough);
        accumR += slotAlbedo[0];
        accumG += slotAlbedo[1];
        accumB += slotAlbedo[2];
        accumRough += slotRough;
        ++metricSlots;

        auto emitTexture = [&](const SourceImage& img, TextureKind kind, const std::string& suffix,
            std::string& outRelPath) -> bool {
            if (!img.IsValid())
                return true;
            const std::string rel = prefix + suffix + ".ktx2";
            CompressedTextureStats stats;
            if (!CompressAndWriteKtx2(img, kind, alphaMask && kind == TextureKind::AlbedoSrgb,
                    outSlot.alphaCutoff, options.compression, options.encoder, options.externalEncoderPath,
                    options.workerThreads, assetDir / rel, stats, error))
                return false;
            outRelPath = rel;
            outSlot.estimatedVramBytes += stats.compressedMipBytes;
            totalRawBytes += stats.rawRgba8MipBytes;
            totalCompBytes += stats.compressedMipBytes;
            return true;
        };

        if (!emitTexture(albedoImg, TextureKind::AlbedoSrgb, "albedo", outSlot.albedoTex))
            return false;
        if (!emitTexture(normalImg, TextureKind::NormalUnorm, "normal", outSlot.normalTex))
            return false;
        if (!emitTexture(ormImg, TextureKind::OrmUnorm, "orm", outSlot.ormTex))
            return false;
        if (!emitTexture(emissiveImg, TextureKind::EmissiveSrgb, "emissive", outSlot.emissiveTex))
            return false;
        if (!emitTexture(heightImg, TextureKind::HeightUnorm, "height", outSlot.heightTex))
            return false;

        if (!options.skipPreview)
        {
            previewOwners[matIdx].albedo = std::move(albedoImg);
            previewOwners[matIdx].normal = std::move(normalImg);
            previewOwners[matIdx].orm = std::move(ormImg);
            previewOwners[matIdx].height = std::move(heightImg);
            auto& pm = previewMaterials[matIdx];
            pm.baseColorFactor = outSlot.baseColorFactor;
            pm.metallicFactor = outSlot.metallicFactor;
            pm.roughnessFactor = outSlot.roughnessFactor;
            pm.normalScale = outSlot.normalScale;
            pm.occlusionStrength = outSlot.occlusionStrength;
            pm.alphaCutoff = outSlot.alphaCutoff;
            pm.alphaMask = alphaMask;
            pm.doubleSided = outSlot.doubleSided;
            pm.albedo = previewOwners[matIdx].albedo.IsValid() ? &previewOwners[matIdx].albedo : nullptr;
            pm.normal = previewOwners[matIdx].normal.IsValid() ? &previewOwners[matIdx].normal : nullptr;
            pm.orm = previewOwners[matIdx].orm.IsValid() ? &previewOwners[matIdx].orm : nullptr;
            pm.height = previewOwners[matIdx].height.IsValid() ? &previewOwners[matIdx].height : nullptr;
        }

        entry.materials.push_back(std::move(outSlot));
    }

    if (metricSlots > 0)
    {
        entry.metrics.averageAlbedoLinear = {
            static_cast<float>(accumR / static_cast<double>(metricSlots)),
            static_cast<float>(accumG / static_cast<double>(metricSlots)),
            static_cast<float>(accumB / static_cast<double>(metricSlots)),
        };
        entry.metrics.averageRoughness = static_cast<float>(accumRough / static_cast<double>(metricSlots));
    }
    entry.estimatedVramBytes = totalCompBytes;
    entry.scaleClass = InferScaleClass(entry);

    if (!options.skipPreview)
    {
        const fs::path sheetPath = assetDir / "preview_sheet.png";
        std::string previewErr;
        const bool previewOk = source.isSurfaceMaterial
            ? (!previewMaterials.empty() && RenderSurfacePreviewSheet(previewMaterials.front(),
                entry.physicalTileSizeM, sheetPath, previewErr))
            : RenderMeshPreviewSheet(geom.meshData, previewMaterials, sheetPath, previewErr);
        if (previewOk)
        {
            entry.previewContactSheet = "preview_sheet.png";
            entry.previewViews = source.isSurfaceMaterial
                ? std::vector<std::string>{"sphere", "albedo", "normal", "orm_height"}
                : std::vector<std::string>{"front", "side", "top", "iso45"};
            outResult.previewSheetPath = sheetPath;
        }
        else if (!previewErr.empty())
        {
            outResult.warnings.push_back("Preview sheet generation failed: " + previewErr);
        }
    }

    if (!AssetCatalog::SaveAssetManifest(entry.manifestPath, entry, error))
        return false;

    outEntry = std::move(entry);
    outResult.rawRgba8VramBytes = totalRawBytes;
    outResult.compressedVramBytes = totalCompBytes;
    const auto tEnd = std::chrono::steady_clock::now();
    outResult.elapsedMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();
    return true;
}

bool RunAssetIngestBatch(const IngestOptions& options, BatchIngestReport& outReport, std::string& error)
{
    error.clear();
    outReport = {};
    outReport.libraryRoot = options.libraryRoot;

    if (options.sourcePath.empty() || options.libraryRoot.empty())
    {
        error = "Both sourcePath and libraryRoot are required.";
        return false;
    }

    const auto sources = DiscoverSourceAssets(options.sourcePath);
    if (sources.empty())
    {
        error = "No ingestible assets (.glb/.gltf/.fbx or PBR texture folders) found under: " +
            options.sourcePath.u8string();
        return false;
    }

    // Preserve any existing catalog entries in the target library while merging newly ingested assets.
    std::map<std::string, AssetCatalogEntry> mergedEntries;
    {
        std::error_code ec;
        if (fs::exists(options.libraryRoot, ec) && fs::is_directory(options.libraryRoot, ec))
        {
            AssetCatalog existingCatalog;
            std::string ignoreErr;
            if (existingCatalog.MountLibrary(options.libraryRoot, ignoreErr))
            {
                std::size_t offset = 0;
                while (true)
                {
                    AssetSearchQuery q;
                    q.offset = offset;
                    q.limit = 64u;
                    const auto page = existingCatalog.Search(q);
                    for (const auto* e : page.items)
                    {
                        if (e)
                            mergedEntries[e->id] = *e;
                    }
                    if (page.items.empty() || offset + page.items.size() >= page.total)
                        break;
                    offset += page.items.size();
                }
            }
        }
    }

    for (const auto& src : sources)
    {
        IngestOptions perItem = options;
        if (sources.size() > 1)
        {
            // Single-asset overrides only make sense when ingesting one asset.
            perItem.idOverride.clear();
            perItem.displayNameOverride.clear();
        }
        AssetCatalogEntry entry;
        AssetIngestResult res;
        std::string itemErr;
        if (IngestSingleAsset(src, perItem, entry, res, itemErr))
        {
            mergedEntries[entry.id] = std::move(entry);
            if (res.skipped)
                ++outReport.skipped;
            else
                ++outReport.ingested;
            outReport.items.push_back(std::move(res));
        }
        else
        {
            ++outReport.failed;
            outReport.errors.push_back(src.u8string() + ": " + itemErr);
        }
    }

    std::vector<AssetCatalogEntry> sortedEntries;
    sortedEntries.reserve(mergedEntries.size());
    for (auto& [_, e] : mergedEntries)
        sortedEntries.push_back(std::move(e));

    if (!AssetCatalog::SaveCatalog(options.libraryRoot / "catalog.json", sortedEntries, error))
        return false;

    if (outReport.failed > 0 && outReport.ingested == 0 && outReport.skipped == 0)
    {
        error = outReport.errors.front();
        return false;
    }
    return true;
}

} // namespace Aurora::Ingest
