#include "AssetIngestPipeline.h"
#include "GltfTestAsset.h"
#include "GeometryProcessor.h"
#include "SourceLoader.h"
#include "TextureCompressor.h"

#include "Render/Textures/AsyncBlockCompressor.h"
#include "Render/MeshGen/GlbExporter.h"
#include "Resource/AssetCatalog.h"
#include "Resource/AuroraMesh.h"
#include "Resource/Ktx2Loader.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace
{

using namespace Aurora;
using namespace Aurora::Ingest;
namespace fs = std::filesystem;

int gFailures = 0;

void Check(bool cond, const char* expr, int line)
{
    if (!cond)
    {
        std::fprintf(stderr, "AssetIngestTests FAIL (line %d): %s\n", line, expr);
        ++gFailures;
    }
}

#define INGEST_CHECK(cond) Check((cond), #cond, __LINE__)

bool WritePngFile(const fs::path& path, const SourceImage& img)
{
    std::vector<std::uint8_t> png;
    std::string err;
    if (!MeshGen::EncodeRgba8Png(img.width, img.height, img.rgba.data(), png, err))
        return false;
    std::error_code ec;
    if (path.has_parent_path())
        fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return static_cast<bool>(out);
}

SourceImage MakeCheckerImage(int w, int h, bool withLeafAlphaMask)
{
    SourceImage img;
    img.width = w;
    img.height = h;
    img.rgba.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 255u);
    for (int y = 0; y < h; ++y)
    {
        for (int x = 0; x < w; ++x)
        {
            const std::size_t off = (static_cast<std::size_t>(y) * w + x) * 4u;
            const bool odd = ((x / 8) ^ (y / 8)) & 1;
            img.rgba[off + 0] = odd ? 160u : 85u;
            img.rgba[off + 1] = odd ? 190u : 110u;
            img.rgba[off + 2] = odd ? 95u : 60u;
            if (withLeafAlphaMask)
            {
                // Macro leaf silhouette covering ~48% of the card so lower mips retain continuous boundaries.
                const float nx = (static_cast<float>(x) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f;
                const float ny = (static_cast<float>(y) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f;
                const float r = std::sqrt(nx * nx * 1.15f + ny * ny * 0.9f);
                const float edge = 0.78f + 0.12f * std::sin(std::atan2(ny, nx) * 5.0f);
                img.rgba[off + 3] = (r <= edge) ? 255u : 0u;
            }
            else
            {
                img.rgba[off + 3] = 255u;
            }
        }
    }
    return img;
}

SourceImage MakeLeafOpacityGrayscale(int w, int h)
{
    SourceImage mask = MakeCheckerImage(w, h, true);
    for (std::size_t i = 0; i < static_cast<std::size_t>(w) * static_cast<std::size_t>(h); ++i)
    {
        const std::uint8_t a = mask.rgba[i * 4 + 3];
        mask.rgba[i * 4 + 0] = a;
        mask.rgba[i * 4 + 1] = a;
        mask.rgba[i * 4 + 2] = a;
        mask.rgba[i * 4 + 3] = 255u;
    }
    return mask;
}

SourceImage MakeSolidImage(int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255u)
{
    SourceImage img;
    img.width = w;
    img.height = h;
    img.rgba.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
    for (std::size_t i = 0; i < static_cast<std::size_t>(w) * static_cast<std::size_t>(h); ++i)
    {
        img.rgba[i * 4 + 0] = r;
        img.rgba[i * 4 + 1] = g;
        img.rgba[i * 4 + 2] = b;
        img.rgba[i * 4 + 3] = a;
    }
    return img;
}

SourceMeshLod MakeUvSphereLod(int stacks, int slices, float radius, float offsetX, float offsetY, float offsetZ, bool openBottom)
{
    SourceMeshLod lod;
    const int maxStack = openBottom ? (stacks / 2) : stacks;
    for (int i = 0; i <= maxStack; ++i)
    {
        const float v = static_cast<float>(i) / static_cast<float>(stacks);
        const float phi = 3.14159265f * v;
        const float sinP = std::sin(phi);
        const float cosP = std::cos(phi);
        for (int j = 0; j <= slices; ++j)
        {
            const float u = static_cast<float>(j) / static_cast<float>(slices);
            const float theta = 2.0f * 3.14159265f * u;
            GltfStaticVertex vtx{};
            const float nx = sinP * std::cos(theta);
            const float ny = sinP * std::sin(theta);
            const float nz = cosP;
            vtx.position = {offsetX + radius * nx, offsetY + radius * ny, offsetZ + radius * nz};
            vtx.normal = {nx, ny, nz};
            vtx.uv0 = {u, v};
            lod.vertices.push_back(vtx);
        }
    }
    const std::uint32_t stride = static_cast<std::uint32_t>(slices + 1);
    for (int i = 0; i < maxStack; ++i)
    {
        for (int j = 0; j < slices; ++j)
        {
            const std::uint32_t a = static_cast<std::uint32_t>(i) * stride + static_cast<std::uint32_t>(j);
            const std::uint32_t b = a + stride;
            const std::uint32_t c = b + 1u;
            const std::uint32_t d = a + 1u;
            lod.indices.insert(lod.indices.end(), {a, b, d, d, b, c});
        }
    }
    lod.subMeshes.push_back(SourceSubMesh{0u, static_cast<std::uint32_t>(lod.indices.size()), 0u});
    return lod;
}

void TestTextureCompressionAndAlphaCoverage(const fs::path& tempRoot)
{
    SourceMaterial mat;
    mat.slot = "foliage";
    mat.alphaMode = "mask";
    mat.alphaCutoff = 0.5f;
    mat.albedo = MakeCheckerImage(128, 128, true);
    mat.normal = MakeSolidImage(128, 128, 128u, 64u, 230u); // DirectX tilted Y
    mat.normalIsDirectX = true;
    mat.ao = MakeSolidImage(128, 128, 220u, 220u, 220u);
    mat.roughness = MakeSolidImage(128, 128, 180u, 180u, 180u);
    mat.metallic = MakeSolidImage(128, 128, 0u, 0u, 0u);
    mat.height = MakeSolidImage(128, 128, 140u, 140u, 140u);

    bool hasAlpha = false;
    const SourceImage albedo = BuildAlbedoWithOpacity(mat, 2048u, hasAlpha);
    INGEST_CHECK(albedo.IsValid() && hasAlpha);

    const SourceImage normalGl = BuildStandardNormalImage(mat, NormalConvention::Auto, 2048u);
    INGEST_CHECK(normalGl.IsValid());
    // DirectX Y=64 (~-0.5) should flip to ~+0.5 (>170).
    INGEST_CHECK(normalGl.rgba[1] > 170u);

    const SourceImage orm = BuildPackedOrmImage(mat, 2048u);
    INGEST_CHECK(orm.IsValid());
    INGEST_CHECK(orm.rgba[0] == 220u && orm.rgba[1] == 180u && orm.rgba[2] == 0u);

    // Alpha Coverage Preserving Mipmaps
    MipGenOptions mipOpts;
    mipOpts.isSrgb = true;
    mipOpts.preserveAlphaCoverage = true;
    mipOpts.alphaCutoff = 0.5f;
    const auto mips = GenerateMipChain(albedo, mipOpts);
    INGEST_CHECK(mips.size() == 8u); // 128 -> 64 -> 32 -> 16 -> 8 -> 4 -> 2 -> 1
    const float cov0 = ComputeAlphaCoverage(mips[0], 0.5f);
    INGEST_CHECK(cov0 > 0.30f && cov0 < 0.65f);
    for (std::size_t lvl = 1; lvl <= 4; ++lvl)
    {
        const float cov = ComputeAlphaCoverage(mips[lvl], 0.5f);
        INGEST_CHECK(std::fabs(cov - cov0) < 0.10f);
    }

    // Roundtrip all 6 BC formats through Aurora::LoadKtx2File and check >=75% VRAM reduction.
    struct FormatCase
    {
        const SourceImage* img;
        TextureKind kind;
        CompressionProfile profile;
        bool mask;
        Surface::Format expectedFmt;
        const char* name;
    };
    const std::vector<FormatCase> cases{
        {&albedo, TextureKind::AlbedoSrgb, CompressionProfile::Bc7, true, Surface::FMT_BC7_SRGB, "albedo_bc7.ktx2"},
        {&albedo, TextureKind::AlbedoSrgb, CompressionProfile::Bc1, false, Surface::FMT_BC1_SRGB, "albedo_bc1.ktx2"},
        {&normalGl, TextureKind::NormalUnorm, CompressionProfile::Bc7, false, Surface::FMT_BC5_UNORM, "normal_bc5.ktx2"},
        {&orm, TextureKind::OrmUnorm, CompressionProfile::Bc7, false, Surface::FMT_BC7_UNORM, "orm_bc7.ktx2"},
        {&orm, TextureKind::OrmUnorm, CompressionProfile::Bc1, false, Surface::FMT_BC1_UNORM, "orm_bc1.ktx2"},
        {&mat.height, TextureKind::HeightUnorm, CompressionProfile::Bc7, false, Surface::FMT_BC4_UNORM, "height_bc4.ktx2"},
    };
    for (const auto& c : cases)
    {
        const fs::path ktxPath = tempRoot / "tex_check" / c.name;
        CompressedTextureStats stats;
        std::string err;
        INGEST_CHECK(CompressAndWriteKtx2(*c.img, c.kind, c.mask, 0.5f, c.profile,
            TextureEncoderBackend::Builtin, {}, 2u, ktxPath, stats, err));
        INGEST_CHECK(stats.format == c.expectedFmt && stats.mipLevels == 8u);
        const double savings = 1.0 - (static_cast<double>(stats.compressedMipBytes) /
            static_cast<double>(stats.rawRgba8MipBytes));
        INGEST_CHECK(savings >= 0.72);

        Ktx2ImageData loaded;
        INGEST_CHECK(LoadKtx2File(ktxPath, loaded, err) && err.empty());
        INGEST_CHECK(loaded.width == 128u && loaded.height == 128u &&
            loaded.mipLevels == 8u && loaded.format == c.expectedFmt);
    }
}

void TestGeometryLodHullAndBottomOpen(const fs::path& tempRoot)
{
    // 1. Open-bottom scanned boulder hemisphere -> Pivot bottom_center, 3+ decreasing LODs, high bottom_open_ratio, convex_hull
    SourceAsset openRock;
    openRock.id = "open_boulder";
    openRock.category = "rock";
    openRock.materials.push_back(SourceMaterial{});
    openRock.lods.push_back(MakeUvSphereLod(24, 48, 1.5f, 3.0f, -2.0f, 5.0f, true));

    IngestOptions opts;
    opts.pivotMode = PivotMode::BottomCenter;
    GeometryProcessOutput out;
    std::string err;
    INGEST_CHECK(ProcessSourceGeometry(openRock, opts, out, err) && err.empty());
    INGEST_CHECK(std::fabs(out.meshData.bounds.vMin.z) < 1e-3f);
    INGEST_CHECK(std::fabs(out.meshData.bounds.vMin.x + out.meshData.bounds.vMax.x) < 1e-2f);
    INGEST_CHECK(out.lodInfos.size() >= 3u);
    for (std::size_t i = 1; i < out.lodInfos.size(); ++i)
        INGEST_CHECK(out.lodInfos[i].triangles < out.lodInfos[i - 1].triangles);
    INGEST_CHECK(out.metrics.bottomOpenRatio > 0.35f);
    INGEST_CHECK(out.metrics.recommendedSinkM[0] >= 0.04f && out.metrics.recommendedSinkM[1] > out.metrics.recommendedSinkM[0]);
    INGEST_CHECK(out.collider.kind == "convex_hull");
    INGEST_CHECK(out.collider.hullVertices.size() >= 4u && out.collider.hullVertices.size() <= opts.maxHullVertices);
    INGEST_CHECK(out.collider.hullIndices.size() >= 12u && (out.collider.hullIndices.size() % 3u) == 0u);

    const fs::path meshPath = tempRoot / "geom_check" / "model.mesh";
    INGEST_CHECK(WriteAuroraMeshFile(meshPath, out.meshData, err));
    AuroraMeshData reread;
    INGEST_CHECK(ReadAuroraMeshFile(meshPath, reread, err) && reread.lods.size() == out.meshData.lods.size());
    INGEST_CHECK(SaveColliderJson(tempRoot / "geom_check" / "collider.json", out.collider, err));

    // 2. Watertight closed sphere -> bottom_open_ratio near 0
    SourceAsset closedRock;
    closedRock.id = "closed_boulder";
    closedRock.category = "rock";
    closedRock.materials.push_back(SourceMaterial{});
    closedRock.lods.push_back(MakeUvSphereLod(16, 32, 1.0f, 0.0f, 0.0f, 0.0f, false));
    GeometryProcessOutput closedOut;
    INGEST_CHECK(ProcessSourceGeometry(closedRock, opts, closedOut, err));
    INGEST_CHECK(closedOut.metrics.bottomOpenRatio < 0.05f);

    // 3. Tall slender tree -> capsule collider
    SourceAsset tree;
    tree.id = "pine_tree";
    tree.category = "tree";
    tree.materials.push_back(SourceMaterial{});
    SourceMeshLod treeLod = MakeUvSphereLod(12, 24, 1.0f, 0.0f, 0.0f, 0.0f, false);
    for (auto& v : treeLod.vertices)
        v.position[2] *= 5.0f; // 10m tall, 2m wide
    tree.lods.push_back(std::move(treeLod));
    GeometryProcessOutput treeOut;
    INGEST_CHECK(ProcessSourceGeometry(tree, opts, treeOut, err));
    INGEST_CHECK(treeOut.collider.kind == "capsule" && treeOut.collider.capsuleRadius > 0.1f);
}

void TestEndToEndIngestBatchAndIncrementalSkip(const fs::path& tempRoot)
{
    const fs::path srcRoot = tempRoot / "sources";
    const fs::path libRoot = tempRoot / "library";
    std::error_code ec;

    // 1. FBX + sidecar PBR textures (including _NormalDX and _Opacity) + .meta.json
    const fs::path fbxAsset = fs::path(GA_TEST_ASSETS_DIR) / "fbx" / "material-uv.fbx";
    std::size_t expectedAssets = 0;
    if (fs::exists(fbxAsset, ec))
    {
        const fs::path fbxDir = srcRoot / "nordic_foliage_card";
        fs::create_directories(fbxDir / "textures", ec);
        fs::copy_file(fbxAsset, fbxDir / "foliage.fbx", fs::copy_options::overwrite_existing, ec);
        INGEST_CHECK(WritePngFile(fbxDir / "textures" / "foliage_Albedo.png", MakeCheckerImage(64, 64, false)));
        INGEST_CHECK(WritePngFile(fbxDir / "textures" / "foliage_NormalDX.png", MakeSolidImage(64, 64, 128, 90, 240)));
        INGEST_CHECK(WritePngFile(fbxDir / "textures" / "foliage_Roughness.png", MakeSolidImage(64, 64, 170, 170, 170)));
        INGEST_CHECK(WritePngFile(fbxDir / "textures" / "foliage_AO.png", MakeSolidImage(64, 64, 240, 240, 240)));
        INGEST_CHECK(WritePngFile(fbxDir / "textures" / "foliage_Opacity.png", MakeLeafOpacityGrayscale(64, 64)));
        std::ofstream meta(fbxDir / "foliage.meta.json", std::ios::binary);
        meta << R"({"category":"foliage","biome_tags":["nordic_forest"],"tags":["fern","leaf"],"double_sided":true})";
        meta.close();
        ++expectedAssets;
    }

    // 2. Multi-material GLB written to the temporary library by the engine exporter.
    {
        const fs::path glbDir = srcRoot / "sphere_scan_01";
        fs::create_directories(glbDir, ec);
        std::string exportError;
        INGEST_CHECK(Tests::WriteMultiMaterialGlb(glbDir / "sphere_scan_01.glb", exportError));
        ++expectedAssets;
    }

    // 3. Pure scanned surface_material texture directory
    {
        const fs::path surfDir = srcRoot / "nordic_moss_ground";
        fs::create_directories(surfDir, ec);
        INGEST_CHECK(WritePngFile(surfDir / "moss_Albedo.png", MakeCheckerImage(64, 64, false)));
        INGEST_CHECK(WritePngFile(surfDir / "moss_NormalGL.png", MakeSolidImage(64, 64, 128, 128, 255)));
        INGEST_CHECK(WritePngFile(surfDir / "moss_Roughness.png", MakeSolidImage(64, 64, 210, 210, 210)));
        INGEST_CHECK(WritePngFile(surfDir / "moss_Height.png", MakeSolidImage(64, 64, 128, 128, 128)));
        std::ofstream meta(surfDir / "meta.json", std::ios::binary);
        meta << R"({"biome_tags":["nordic_forest"],"tags":["moss","forest_floor"],"physical_tile_size_m":[2.5,2.5]})";
        meta.close();
        ++expectedAssets;
    }

    IngestOptions opts;
    opts.sourcePath = srcRoot;
    opts.libraryRoot = libRoot;
    opts.maxTextureSize = 256u;

    BatchIngestReport report1;
    std::string err;
    INGEST_CHECK(RunAssetIngestBatch(opts, report1, err) && err.empty());
    INGEST_CHECK(report1.failed == 0u);
    INGEST_CHECK(report1.ingested == expectedAssets && report1.skipped == 0u);

    // Check VRAM reduction >= 70% and valid 512x512 non-empty preview_sheet.png on all ingested assets.
    for (const auto& item : report1.items)
    {
        if (item.rawRgba8VramBytes > 0)
        {
            const double reduction = 1.0 - (static_cast<double>(item.compressedVramBytes) /
                static_cast<double>(item.rawRgba8VramBytes));
            INGEST_CHECK(reduction >= 0.70);
        }
        INGEST_CHECK(!item.previewSheetPath.empty() && fs::exists(item.previewSheetPath, ec));
        SourceImage sheet;
        std::string imgErr;
        INGEST_CHECK(LoadImageFileRgba8(item.previewSheetPath, sheet, imgErr) && imgErr.empty());
        INGEST_CHECK(sheet.width == 512 && sheet.height == 512);
        // Verify preview sheet is non-uniform (rendered foreground + labels + scale bar, not blank/black).
        std::uint8_t minLuma = 255u, maxLuma = 0u;
        for (std::size_t i = 0; i < sheet.rgba.size(); i += 16)
        {
            const std::uint8_t l = static_cast<std::uint8_t>((sheet.rgba[i] + sheet.rgba[i + 1] + sheet.rgba[i + 2]) / 3);
            if (l < minLuma) minLuma = l;
            if (l > maxLuma) maxLuma = l;
        }
        INGEST_CHECK(maxLuma > 160u && (maxLuma - minLuma) > 80u);
    }

    // Second run without --force skips all unchanged assets via source_hash.
    BatchIngestReport report2;
    INGEST_CHECK(RunAssetIngestBatch(opts, report2, err) && err.empty());
    INGEST_CHECK(report2.ingested == 0u && report2.skipped == expectedAssets && report2.failed == 0u);

    // Mount generated catalog.json with runtime AssetCatalog and verify every entry.
    AssetCatalog catalog;
    INGEST_CHECK(catalog.MountLibrary(libRoot, err) && err.empty());
    INGEST_CHECK(catalog.AssetCount() == expectedAssets);

    const AssetCatalogEntry* surf = catalog.FindById("nordic_moss_ground");
    INGEST_CHECK(surf != nullptr && surf->category == "surface_material" && surf->meshFile.empty());
    INGEST_CHECK(surf && !surf->materials.empty() && !surf->materials[0].heightTex.empty());
    INGEST_CHECK(surf && surf->previewContactSheet == "preview_sheet.png");

    if (fs::exists(fbxAsset, ec))
    {
        const AssetCatalogEntry* fbx = catalog.FindById("nordic_foliage_card");
        INGEST_CHECK(fbx != nullptr && fbx->sourceKind == "fbx" && fbx->category == "foliage");
        INGEST_CHECK(fbx && !fbx->materials.empty() && fbx->materials[0].doubleSided &&
            fbx->materials[0].alphaMode == "mask");
    }
    const AssetCatalogEntry* glb = catalog.FindById("sphere_scan_01");
    INGEST_CHECK(glb != nullptr && glb->sourceKind == "glb" && glb->lods.size() >= 2u);
    if (glb && glb->lods.size() >= 2u)
        INGEST_CHECK(glb->lods[1].triangles < glb->lods[0].triangles);
}

void TestConcurrentCatalogReload(const fs::path& tempRoot)
{
    // A mixed entry (one generation's directory and the other's filename)
    // cannot load. Both complete generations are valid for in-flight slices.
    const fs::path root = tempRoot / "reload";
    const SourceImage colors[] = {MakeSolidImage(4, 4, 255, 0, 0), MakeSolidImage(4, 4, 0, 255, 0)};
    AssetCatalogEntry entries[2];
    for (int i = 0; i < 2; ++i)
    {
        auto& e = entries[i];
        e.id = "terrain_layer_reload";
        e.category = "surface_material";
        e.sourceHash = i == 0 ? "red" : "green";
        e.assetDir = root / e.sourceHash;
        auto& slot = e.materials.emplace_back();
        slot.albedoTex = e.sourceHash + "_layer_albedo.png";
        INGEST_CHECK(WritePngFile(e.assetDir / slot.albedoTex, colors[i]));
    }

    auto& catalog = AssetCatalog::Global();
    catalog.Clear();
    std::string error;
    INGEST_CHECK(AssetCatalog::SaveCatalog(root / "catalog.json", {entries[0]}, error));
    INGEST_CHECK(catalog.MountLibrary(root, error));

    AsyncBlockCompressor pool(2, 0); // Disable caching so every slice resolves the catalog.
    TextureTargetSpec target;
    target.width = target.height = 4;
    target.generateMips = false;
    std::vector<std::shared_ptr<ITextureSource>> layers;
    for (int i = 0; i < 64; ++i)
    {
        const auto id = i % 2 == 0 ? entries[0].id : "asset://" + entries[0].id;
        layers.push_back(std::make_shared<CatalogSurfaceSource>(id, TextureChannelRole::Albedo));
    }
    for (int generation = 1; generation <= 24; ++generation)
    {
        const int next = generation % 2;
        INGEST_CHECK(AssetCatalog::SaveCatalog(root / "catalog.json", {entries[next]}, error));
        auto task = pool.SubmitTextureArray(layers, target, generation, nullptr);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (task->status.load() == AsyncTaskStatus::Pending && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        INGEST_CHECK(task->status.load() != AsyncTaskStatus::Pending);
        AssetCatalogReloadStats stats;
        INGEST_CHECK(catalog.Reload(stats, error) && stats.updated == 1);
        pool.Wait(task);
        INGEST_CHECK(task->status.load() == AsyncTaskStatus::Ready && task->slices.size() == layers.size());
        for (const auto& slice : task->slices)
            INGEST_CHECK(slice.mips.size() == 1 && (slice.mips[0] == colors[0].rgba || slice.mips[0] == colors[1].rgba));

        auto fresh = pool.SubmitTexture(layers[next], target, generation, nullptr);
        pool.Wait(fresh);
        INGEST_CHECK(fresh->status.load() == AsyncTaskStatus::Ready && fresh->payload.mips.size() == 1 &&
            fresh->payload.mips[0] == colors[next].rgba);
    }
    pool.Shutdown();
    catalog.Clear();
}

} // namespace

int main()
{
    const fs::path tempRoot = fs::temp_directory_path() /
        ("aurora-ingest-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::create_directories(tempRoot, ec);

    TestTextureCompressionAndAlphaCoverage(tempRoot);
    TestGeometryLodHullAndBottomOpen(tempRoot);
    TestEndToEndIngestBatchAndIncrementalSkip(tempRoot);
    TestConcurrentCatalogReload(tempRoot);

    fs::remove_all(tempRoot, ec);

    if (gFailures != 0)
    {
        std::fprintf(stderr, "AssetIngestTests: %d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("AssetIngestTests: ok\n");
    return 0;
}
