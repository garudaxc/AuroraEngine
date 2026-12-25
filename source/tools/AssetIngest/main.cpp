#include "AssetIngestPipeline.h"
#include "tinygltf/json.hpp"

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace
{

using namespace Aurora::Ingest;
namespace fs = std::filesystem;

void PrintUsage()
{
    std::cout
        << "AuroraEngine AssetIngest - Offline Scanned Asset Compiler (.glb/.gltf/.fbx/surface -> .mesh + .ktx2 + catalog.json)\n"
        << "Usage:\n"
        << "  AssetIngest --src <file_or_dir> --library <library_root> [options]\n\n"
        << "Options:\n"
        << "  --id <asset_id>                       Override asset ID (single asset)\n"
        << "  --name <display_name>                 Override display name (single asset)\n"
        << "  --category <cat>                      Category (rock|tree|foliage|shrub|debris|prop|surface_material)\n"
        << "  --subcategory <subcat>                Subcategory (e.g. boulder, conifer, cliff)\n"
        << "  --biome <tag>                         Biome tag (repeatable or comma-separated)\n"
        << "  --tag <tag>                           Semantic tag (repeatable or comma-separated)\n"
        << "  --max-tex <pixels>                    Max texture dimension (default: 2048; range: 64..4096)\n"
        << "  --pivot <bottom_center|center|preserve>  Pivot normalization mode (default: bottom_center)\n"
        << "  --normal-convention <auto|gl|dx>      Normal map green channel convention (default: auto)\n"
        << "  --compression <bc7|bc1>               Color/ORM compression profile (default: bc7)\n"
        << "  --lod-ratios <r0,r1,...>              LOD triangle ratios (default: 1.0,0.4,0.15,0.04)\n"
        << "  --encoder <builtin|external>          Texture compression backend (default: builtin)\n"
        << "  --external-encoder <path>             External encoder executable path (when --encoder external)\n"
        << "  --threads <N>                         Worker threads for BC compression (0 = auto)\n"
        << "  --skip-preview                        Skip baking 512x512 preview_sheet.png\n"
        << "  --force                               Rebuild even when source_hash is unchanged\n"
        << "  --json                                Print machine-readable JSON report to stdout\n"
        << "  --help                                Show this help message\n";
}

std::vector<std::string> SplitCsv(const std::string& s)
{
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string tok;
    while (std::getline(ss, tok, ','))
    {
        if (!tok.empty())
            out.push_back(tok);
    }
    return out;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try
    {
        IngestOptions opts;
        bool jsonOutput = false;

        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];
            auto nextW = [&]() -> std::wstring {
                if (++i >= argc)
                    throw std::runtime_error("Missing value for argument.");
                return std::wstring(argv[i]);
            };
            auto nextUtf8 = [&]() -> std::string {
                return fs::path(nextW()).u8string();
            };

            if (arg == L"--help" || arg == L"-h")
            {
                PrintUsage();
                return EXIT_SUCCESS;
            }
            else if (arg == L"--src")
                opts.sourcePath = fs::absolute(nextW());
            else if (arg == L"--library")
                opts.libraryRoot = fs::absolute(nextW());
            else if (arg == L"--id")
                opts.idOverride = nextUtf8();
            else if (arg == L"--name")
                opts.displayNameOverride = nextUtf8();
            else if (arg == L"--category")
                opts.categoryOverride = nextUtf8();
            else if (arg == L"--subcategory")
                opts.subcategoryOverride = nextUtf8();
            else if (arg == L"--biome")
            {
                for (const auto& t : SplitCsv(nextUtf8()))
                    opts.biomeTags.push_back(t);
            }
            else if (arg == L"--tag" || arg == L"--tags")
            {
                for (const auto& t : SplitCsv(nextUtf8()))
                    opts.tags.push_back(t);
            }
            else if (arg == L"--max-tex")
            {
                const unsigned long v = std::stoul(nextUtf8());
                if (v < 64 || v > 4096)
                    throw std::runtime_error("--max-tex must be in [64, 4096].");
                opts.maxTextureSize = static_cast<std::uint32_t>(v);
            }
            else if (arg == L"--pivot")
            {
                const std::string v = nextUtf8();
                if (v == "bottom_center") opts.pivotMode = PivotMode::BottomCenter;
                else if (v == "center") opts.pivotMode = PivotMode::Center;
                else if (v == "preserve") opts.pivotMode = PivotMode::Preserve;
                else throw std::runtime_error("Invalid --pivot (expected bottom_center|center|preserve).");
            }
            else if (arg == L"--normal-convention")
            {
                const std::string v = nextUtf8();
                if (v == "auto") opts.normalConvention = NormalConvention::Auto;
                else if (v == "gl") opts.normalConvention = NormalConvention::OpenGL;
                else if (v == "dx") opts.normalConvention = NormalConvention::DirectX;
                else throw std::runtime_error("Invalid --normal-convention (expected auto|gl|dx).");
            }
            else if (arg == L"--compression")
            {
                const std::string v = nextUtf8();
                if (v == "bc7") opts.compression = CompressionProfile::Bc7;
                else if (v == "bc1") opts.compression = CompressionProfile::Bc1;
                else throw std::runtime_error("Invalid --compression (expected bc7|bc1).");
            }
            else if (arg == L"--lod-ratios")
            {
                opts.lodRatios.clear();
                for (const auto& tok : SplitCsv(nextUtf8()))
                    opts.lodRatios.push_back(std::stof(tok));
                if (opts.lodRatios.empty())
                    throw std::runtime_error("--lod-ratios must contain at least one float.");
            }
            else if (arg == L"--encoder")
            {
                const std::string v = nextUtf8();
                if (v == "builtin") opts.encoder = TextureEncoderBackend::Builtin;
                else if (v == "external") opts.encoder = TextureEncoderBackend::External;
                else throw std::runtime_error("Invalid --encoder (expected builtin|external).");
            }
            else if (arg == L"--external-encoder")
                opts.externalEncoderPath = fs::absolute(nextW());
            else if (arg == L"--threads")
                opts.workerThreads = static_cast<std::uint32_t>(std::stoul(nextUtf8()));
            else if (arg == L"--skip-preview")
                opts.skipPreview = true;
            else if (arg == L"--force")
                opts.forceRebuild = true;
            else if (arg == L"--json")
                jsonOutput = true;
            else
                throw std::runtime_error("Unknown argument: " + fs::path(arg).u8string());
        }

        if (opts.sourcePath.empty() || opts.libraryRoot.empty())
        {
            PrintUsage();
            return EXIT_FAILURE;
        }

        BatchIngestReport report;
        std::string error;
        const bool ok = RunAssetIngestBatch(opts, report, error);

        if (jsonOutput)
        {
            nlohmann::json items = nlohmann::json::array();
            for (const auto& item : report.items)
            {
                items.push_back({
                    {"id", item.id},
                    {"source_kind", item.sourceKind},
                    {"category", item.category},
                    {"skipped", item.skipped},
                    {"output_dir", item.outputDir.generic_u8string()},
                    {"preview_sheet_path", item.previewSheetPath.empty() ? std::string{} : item.previewSheetPath.generic_u8string()},
                    {"lod_triangles", item.lodTriangles},
                    {"raw_rgba8_vram_bytes", item.rawRgba8VramBytes},
                    {"compressed_vram_bytes", item.compressedVramBytes},
                    {"elapsed_ms", item.elapsedMs},
                    {"warnings", item.warnings},
                });
            }
            nlohmann::json out = {
                {"ok", ok && report.failed == 0},
                {"library_root", report.libraryRoot.generic_u8string()},
                {"ingested", report.ingested},
                {"skipped", report.skipped},
                {"failed", report.failed},
                {"items", std::move(items)},
                {"errors", report.errors},
            };
            if (!error.empty())
                out["error"] = error;
            std::cout << out.dump(2) << '\n';
        }
        else
        {
            for (const auto& item : report.items)
            {
                std::cout << (item.skipped ? "[SKIP] " : "[OK]   ") << item.id
                          << " (" << item.sourceKind << ", " << item.category << ")";
                if (!item.lodTriangles.empty())
                {
                    std::cout << " LODs=[";
                    for (std::size_t k = 0; k < item.lodTriangles.size(); ++k)
                    {
                        if (k > 0) std::cout << '/';
                        std::cout << item.lodTriangles[k];
                    }
                    std::cout << "]";
                }
                if (item.compressedVramBytes > 0)
                {
                    const double compKb = static_cast<double>(item.compressedVramBytes) / 1024.0;
                    std::cout << " vram=" << static_cast<std::uint64_t>(compKb) << "KB";
                    if (item.rawRgba8VramBytes > 0)
                    {
                        const double ratio = 100.0 * (1.0 - static_cast<double>(item.compressedVramBytes) /
                            static_cast<double>(item.rawRgba8VramBytes));
                        std::cout << " (-" << static_cast<int>(ratio) << "%)";
                    }
                }
                std::cout << '\n';
            }
            for (const auto& e : report.errors)
                std::cerr << "[FAIL] " << e << '\n';
            if (!ok && !error.empty())
                std::cerr << "AssetIngest error: " << error << '\n';
        }

        return (ok && report.failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    catch (const std::exception& e)
    {
        std::cerr << "AssetIngest exception: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
