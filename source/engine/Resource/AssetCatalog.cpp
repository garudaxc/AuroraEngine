#include "Core/stdheader.h"
#include "Core/Log.h"
#include "Resource/AssetCatalog.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>

namespace Aurora
{
namespace
{

using nlohmann::json;
namespace fs = std::filesystem;

std::string ToLower(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool ContainsInsensitive(std::string_view haystack, std::string_view needleLower)
{
    if (needleLower.empty())
        return true;
    const std::string h = ToLower(haystack);
    return h.find(needleLower) != std::string::npos;
}

bool HasTagInsensitive(const std::vector<std::string>& list, std::string_view wantedLower)
{
    for (const auto& item : list)
    {
        if (ToLower(item) == wantedLower)
            return true;
    }
    return false;
}

template <std::size_t N>
void ReadFloatArray(const json& obj, const char* key, std::array<float, N>& out)
{
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_array() || it->size() != N)
        return;
    for (std::size_t i = 0; i < N; ++i)
    {
        if ((*it)[i].is_number())
            out[i] = (*it)[i].get<float>();
    }
}

void ReadStringArray(const json& obj, const char* key, std::vector<std::string>& out)
{
    out.clear();
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_array())
        return;
    for (const auto& item : *it)
    {
        if (item.is_string())
            out.push_back(item.get<std::string>());
    }
}

bool ReadJsonFile(const fs::path& path, json& outDoc, std::string& error)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        error = "Could not open JSON file: " + path.u8string();
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
    {
        text.erase(0, 3);
    }
    outDoc = json::parse(text, nullptr, false);
    if (outDoc.is_discarded() || !outDoc.is_object())
    {
        error = "Invalid JSON object in: " + path.u8string();
        return false;
    }
    return true;
}

fs::path CanonicalOrNormal(const fs::path& p)
{
    std::error_code ec;
    const fs::path c = fs::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : c;
}

float RelativeLuminance(const std::array<float, 3>& rgb)
{
    return 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
}

std::array<float, 3> MoodAnchorRgb(std::string_view mood)
{
    const std::string m = ToLower(mood);
    if (m == "golden" || m == "warm" || m == "sunset")
        return {0.28f, 0.22f, 0.14f};
    if (m == "arid" || m == "desert")
        return {0.36f, 0.27f, 0.18f};
    if (m == "overcast" || m == "nordic" || m == "misty")
        return {0.16f, 0.18f, 0.17f};
    return {0.22f, 0.22f, 0.20f};
}

} // namespace

float AssetCatalogEntry::MaxDimensionM() const
{
    return (std::max)({metrics.dimensionsM[0], metrics.dimensionsM[1], metrics.dimensionsM[2]});
}

std::uint32_t AssetCatalogEntry::Lod0Triangles() const
{
    return lods.empty() ? 0u : lods.front().triangles;
}

fs::path AssetCatalogEntry::ResolveAssetFile(std::string_view relativeOrAbsolute) const
{
    if (relativeOrAbsolute.empty())
        return {};
    const fs::path p = fs::u8path(std::string(relativeOrAbsolute));
    if (p.is_absolute() || assetDir.empty())
        return p;
    return CanonicalOrNormal(assetDir / p);
}

AssetCatalog& AssetCatalog::Global()
{
    static AssetCatalog instance;
    return instance;
}

std::array<float, 3> AssetCatalog::LinearRgbToLab(const std::array<float, 3>& rgb)
{
    const float r = (std::max)(0.0f, rgb[0]);
    const float g = (std::max)(0.0f, rgb[1]);
    const float b = (std::max)(0.0f, rgb[2]);

    // Linear sRGB -> CIE XYZ (D65 reference white: Xn=0.95047, Yn=1.0, Zn=1.08883)
    const float x = (0.4124564f * r + 0.3575761f * g + 0.1804375f * b) / 0.95047f;
    const float y = (0.2126729f * r + 0.7151522f * g + 0.0721750f * b) / 1.00000f;
    const float z = (0.0193339f * r + 0.1191920f * g + 0.9503041f * b) / 1.08883f;

    auto f = [](float t) -> float {
        constexpr float eps = 216.0f / 24389.0f;
        constexpr float kappa = 24389.0f / 27.0f;
        return t > eps ? std::cbrt(t) : ((kappa * t + 16.0f) / 116.0f);
    };
    const float fx = f(x);
    const float fy = f(y);
    const float fz = f(z);
    return {116.0f * fy - 16.0f, 500.0f * (fx - fy), 200.0f * (fy - fz)};
}

float AssetCatalog::DeltaE76(const std::array<float, 3>& labA, const std::array<float, 3>& labB)
{
    const float dL = labA[0] - labB[0];
    const float da = labA[1] - labB[1];
    const float db = labA[2] - labB[2];
    return std::sqrt(dL * dL + da * da + db * db);
}

bool AssetCatalog::ParseAssetManifestJson(const json& doc, const fs::path& assetDir,
    const fs::path& manifestPath, AssetCatalogEntry& outEntry, std::string& error)
{
    error.clear();
    outEntry = {};
    if (!doc.is_object())
    {
        error = "Asset manifest must be a JSON object.";
        return false;
    }
    const std::string id = doc.value("id", std::string{});
    if (id.empty())
    {
        error = "Asset manifest is missing required string 'id'.";
        return false;
    }

    outEntry.schemaVersion = doc.value("schema_version", 1);
    outEntry.id = id;
    outEntry.displayName = doc.value("display_name", id);
    outEntry.sourceKind = doc.value("source_kind", std::string{});
    outEntry.sourceHash = doc.value("source_hash", std::string{});
    outEntry.category = doc.value("category", std::string{"prop"});
    outEntry.subcategory = doc.value("subcategory", std::string{});
    ReadStringArray(doc, "biome_tags", outEntry.biomeTags);
    ReadStringArray(doc, "tags", outEntry.tags);
    outEntry.scaleClass = doc.value("scale_class", std::string{});
    ReadFloatArray(doc, "physical_tile_size_m", outEntry.physicalTileSizeM);

    if (const auto it = doc.find("metrics"); it != doc.end() && it->is_object())
    {
        const json& m = *it;
        ReadFloatArray(m, "dimensions_m", outEntry.metrics.dimensionsM);
        outEntry.metrics.footprintRadiusM = m.value("footprint_radius_m", 0.0f);
        outEntry.metrics.bottomOpenRatio = m.value("bottom_open_ratio", 0.0f);
        ReadFloatArray(m, "recommended_sink_m", outEntry.metrics.recommendedSinkM);
        outEntry.metrics.maxSlopeDeg = m.value("max_slope_deg", 45.0f);
        outEntry.metrics.alignToNormal = m.value("align_to_normal", false);
        ReadFloatArray(m, "average_albedo_linear", outEntry.metrics.averageAlbedoLinear);
        outEntry.metrics.averageRoughness = m.value("average_roughness", 0.5f);
    }

    if (const auto it = doc.find("mesh"); it != doc.end() && it->is_object())
    {
        const json& meshObj = *it;
        outEntry.meshFile = meshObj.value("file", std::string{});
        if (const auto lodIt = meshObj.find("lods"); lodIt != meshObj.end() && lodIt->is_array())
        {
            for (const auto& l : *lodIt)
            {
                if (!l.is_object())
                    continue;
                AssetLodInfo info;
                info.level = l.value("level", static_cast<std::uint32_t>(outEntry.lods.size()));
                info.triangles = l.value("triangles", 0u);
                info.screenSize = l.value("screen_size", 1.0f);
                outEntry.lods.push_back(info);
            }
        }
    }

    if (const auto it = doc.find("collider"); it != doc.end() && it->is_object())
    {
        outEntry.collider.file = it->value("file", std::string{});
        outEntry.collider.kind = it->value("kind", std::string{});
        outEntry.collider.vertexCount = it->value("vertex_count", 0u);
    }

    std::uint64_t totalVram = 0;
    if (const auto it = doc.find("materials"); it != doc.end() && it->is_array())
    {
        for (const auto& matJson : *it)
        {
            if (!matJson.is_object())
                continue;
            AssetMaterialSlot slot;
            slot.slot = matJson.value("slot", std::string{"default"});
            slot.shadingModel = matJson.value("shading_model", std::string{"standard_pbr"});
            slot.alphaMode = matJson.value("alpha_mode", std::string{"opaque"});
            slot.alphaCutoff = matJson.value("alpha_cutoff", 0.5f);
            slot.doubleSided = matJson.value("double_sided", false);
            slot.normalScale = matJson.value("normal_scale", 1.0f);
            slot.occlusionStrength = matJson.value("occlusion_strength", 1.0f);
            ReadFloatArray(matJson, "base_color_factor", slot.baseColorFactor);
            slot.metallicFactor = matJson.value("metallic_factor", 1.0f);
            slot.roughnessFactor = matJson.value("roughness_factor", 1.0f);
            ReadFloatArray(matJson, "emissive_factor", slot.emissiveFactor);
            if (const auto texIt = matJson.find("textures"); texIt != matJson.end() && texIt->is_object())
            {
                slot.albedoTex = texIt->value("albedo", std::string{});
                slot.normalTex = texIt->value("normal", std::string{});
                slot.ormTex = texIt->value("orm", std::string{});
                slot.emissiveTex = texIt->value("emissive", std::string{});
                slot.heightTex = texIt->value("height", std::string{});
            }
            slot.estimatedVramBytes = matJson.value("estimated_vram_bytes", std::uint64_t{0});
            totalVram += slot.estimatedVramBytes;
            outEntry.materials.push_back(std::move(slot));
        }
    }
    outEntry.estimatedVramBytes = doc.value("estimated_vram_bytes", totalVram);

    if (const auto it = doc.find("preview"); it != doc.end() && it->is_object())
    {
        outEntry.previewContactSheet = it->value("contact_sheet", std::string{});
        ReadStringArray(*it, "views", outEntry.previewViews);
    }

    if (outEntry.scaleClass.empty())
    {
        if (ToLower(outEntry.category) == "surface_material")
            outEntry.scaleClass = "surface";
        else
        {
            const float d = outEntry.MaxDimensionM();
            if (d >= 5.0f) outEntry.scaleClass = "hero_landmark";
            else if (d >= 0.5f) outEntry.scaleClass = "medium_prop";
            else outEntry.scaleClass = "micro_scatter";
        }
    }

    outEntry.assetDir = assetDir.empty() ? manifestPath.parent_path() : assetDir;
    outEntry.manifestPath = manifestPath;
    return true;
}

bool AssetCatalog::LoadAssetManifest(const fs::path& assetJsonPath, AssetCatalogEntry& outEntry, std::string& error)
{
    json doc;
    if (!ReadJsonFile(assetJsonPath, doc, error))
        return false;
    const fs::path norm = CanonicalOrNormal(assetJsonPath);
    return ParseAssetManifestJson(doc, norm.parent_path(), norm, outEntry, error);
}

json AssetCatalog::SerializeAssetManifest(const AssetCatalogEntry& entry)
{
    json doc = {
        {"schema_version", entry.schemaVersion},
        {"id", entry.id},
        {"display_name", entry.displayName.empty() ? entry.id : entry.displayName},
        {"source_kind", entry.sourceKind},
        {"source_hash", entry.sourceHash},
        {"category", entry.category},
        {"subcategory", entry.subcategory},
        {"biome_tags", entry.biomeTags},
        {"tags", entry.tags},
        {"scale_class", entry.scaleClass},
        {"metrics", {
            {"dimensions_m", entry.metrics.dimensionsM},
            {"footprint_radius_m", entry.metrics.footprintRadiusM},
            {"bottom_open_ratio", entry.metrics.bottomOpenRatio},
            {"recommended_sink_m", entry.metrics.recommendedSinkM},
            {"max_slope_deg", entry.metrics.maxSlopeDeg},
            {"align_to_normal", entry.metrics.alignToNormal},
            {"average_albedo_linear", entry.metrics.averageAlbedoLinear},
            {"average_roughness", entry.metrics.averageRoughness},
        }},
    };
    if (entry.physicalTileSizeM[0] > 0.0f && entry.physicalTileSizeM[1] > 0.0f)
        doc["physical_tile_size_m"] = entry.physicalTileSizeM;
    if (!entry.meshFile.empty())
    {
        json lodArr = json::array();
        for (const auto& l : entry.lods)
            lodArr.push_back({{"level", l.level}, {"triangles", l.triangles}, {"screen_size", l.screenSize}});
        doc["mesh"] = {{"file", entry.meshFile}, {"lods", std::move(lodArr)}};
    }
    if (!entry.collider.file.empty() || !entry.collider.kind.empty())
    {
        doc["collider"] = {{"file", entry.collider.file}, {"kind", entry.collider.kind},
            {"vertex_count", entry.collider.vertexCount}};
    }
    json mats = json::array();
    for (const auto& m : entry.materials)
    {
        json textures = json::object();
        if (!m.albedoTex.empty()) textures["albedo"] = m.albedoTex;
        if (!m.normalTex.empty()) textures["normal"] = m.normalTex;
        if (!m.ormTex.empty()) textures["orm"] = m.ormTex;
        if (!m.emissiveTex.empty()) textures["emissive"] = m.emissiveTex;
        if (!m.heightTex.empty()) textures["height"] = m.heightTex;
        mats.push_back({
            {"slot", m.slot},
            {"shading_model", m.shadingModel},
            {"alpha_mode", m.alphaMode},
            {"alpha_cutoff", m.alphaCutoff},
            {"double_sided", m.doubleSided},
            {"normal_scale", m.normalScale},
            {"occlusion_strength", m.occlusionStrength},
            {"base_color_factor", m.baseColorFactor},
            {"metallic_factor", m.metallicFactor},
            {"roughness_factor", m.roughnessFactor},
            {"emissive_factor", m.emissiveFactor},
            {"textures", std::move(textures)},
            {"estimated_vram_bytes", m.estimatedVramBytes},
        });
    }
    doc["materials"] = std::move(mats);
    if (!entry.previewContactSheet.empty())
    {
        doc["preview"] = {{"contact_sheet", entry.previewContactSheet},
            {"views", entry.previewViews.empty()
                ? std::vector<std::string>{"front", "side", "top", "iso45"}
                : entry.previewViews}};
    }
    return doc;
}

bool AssetCatalog::SaveAssetManifest(const fs::path& assetJsonPath, const AssetCatalogEntry& entry, std::string& error)
{
    std::error_code ec;
    if (assetJsonPath.has_parent_path())
        fs::create_directories(assetJsonPath.parent_path(), ec);
    std::ofstream out(assetJsonPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        error = "Could not open asset.json for writing: " + assetJsonPath.u8string();
        return false;
    }
    const std::string dumped = SerializeAssetManifest(entry).dump(2) + "\n";
    out.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
    out.close();
    if (!out)
    {
        error = "Failed writing asset.json: " + assetJsonPath.u8string();
        return false;
    }
    return true;
}

bool AssetCatalog::SaveCatalog(const fs::path& catalogPath, const std::vector<AssetCatalogEntry>& entries, std::string& error)
{
    std::error_code ec;
    const fs::path libraryRoot = catalogPath.parent_path();
    if (!libraryRoot.empty())
        fs::create_directories(libraryRoot, ec);

    json arr = json::array();
    for (const auto& e : entries)
    {
        json item = SerializeAssetManifest(e);
        if (!e.assetDir.empty() && !libraryRoot.empty())
        {
            const fs::path rel = fs::relative(e.assetDir, libraryRoot, ec);
            if (!ec && !rel.empty())
                item["asset_dir"] = rel.generic_u8string();
        }
        arr.push_back(std::move(item));
    }
    json root = {
        {"schema_version", 1},
        {"assets", std::move(arr)},
    };

    const fs::path tempPath = catalogPath.u8string() + ".tmp";
    std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        error = "Could not open catalog temporary file for writing: " + tempPath.u8string();
        return false;
    }
    const std::string dumped = root.dump(2) + "\n";
    out.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
    out.close();
    if (!out)
    {
        error = "Failed writing catalog file: " + tempPath.u8string();
        return false;
    }
    fs::rename(tempPath, catalogPath, ec);
    if (ec)
    {
        fs::remove(catalogPath, ec);
        ec.clear();
        fs::rename(tempPath, catalogPath, ec);
        if (ec)
        {
            error = "Failed moving catalog into place: " + catalogPath.u8string();
            return false;
        }
    }
    return true;
}

bool AssetCatalog::LoadLibraryEntries(const fs::path& libraryRoot,
    std::map<std::string, AssetCatalogEntry>& outEntries, std::string& error) const
{
    std::error_code ec;
    if (!fs::exists(libraryRoot, ec) || !fs::is_directory(libraryRoot, ec))
    {
        error = "Asset library directory does not exist: " + libraryRoot.u8string();
        return false;
    }

    const fs::path catalogPath = libraryRoot / "catalog.json";
    if (fs::exists(catalogPath, ec) && fs::is_regular_file(catalogPath, ec))
    {
        json doc;
        if (!ReadJsonFile(catalogPath, doc, error))
            return false;
        const auto assetsIt = doc.find("assets");
        if (assetsIt == doc.end() || !assetsIt->is_array())
        {
            error = "catalog.json is missing 'assets' array: " + catalogPath.u8string();
            return false;
        }
        for (const auto& item : *assetsIt)
        {
            if (!item.is_object())
                continue;
            const std::string relDir = item.value("asset_dir", std::string{});
            const std::string id = item.value("id", std::string{});
            fs::path assetDir = !relDir.empty()
                ? CanonicalOrNormal(libraryRoot / fs::u8path(relDir))
                : CanonicalOrNormal(libraryRoot / "assets" / fs::u8path(id));
            fs::path manifestPath = assetDir / "asset.json";
            AssetCatalogEntry entry;
            std::string entryErr;
            if (!ParseAssetManifestJson(item, assetDir, manifestPath, entry, entryErr))
            {
                if (GLog)
                    GLog->Warning("AssetCatalog: skipping invalid catalog entry '%s': %s", id.c_str(), entryErr.c_str());
                continue;
            }
            outEntries[entry.id] = std::move(entry);
        }
        return true;
    }

    // Fallback: scan <libraryRoot>/assets/*/asset.json
    const fs::path assetsRoot = libraryRoot / "assets";
    if (!fs::exists(assetsRoot, ec) || !fs::is_directory(assetsRoot, ec))
        return true;
    for (const auto& dirEntry : fs::directory_iterator(assetsRoot, ec))
    {
        if (!dirEntry.is_directory(ec))
            continue;
        const fs::path manifestPath = dirEntry.path() / "asset.json";
        if (!fs::exists(manifestPath, ec) || !fs::is_regular_file(manifestPath, ec))
            continue;
        AssetCatalogEntry entry;
        std::string entryErr;
        if (LoadAssetManifest(manifestPath, entry, entryErr))
            outEntries[entry.id] = std::move(entry);
        else if (GLog)
            GLog->Warning("AssetCatalog: failed reading '%s': %s", manifestPath.u8string().c_str(), entryErr.c_str());
    }
    return true;
}

bool AssetCatalog::MountLibrary(const fs::path& libraryRoot, std::string& error)
{
    const fs::path norm = CanonicalOrNormal(libraryRoot);
    std::map<std::string, AssetCatalogEntry> loaded;
    if (!LoadLibraryEntries(norm, loaded, error))
        return false;
    if (std::find(libraries_.begin(), libraries_.end(), norm) == libraries_.end())
        libraries_.push_back(norm);
    std::unique_lock lock(entriesMutex_);
    for (auto& [id, entry] : loaded)
        entries_[id] = std::move(entry);
    return true;
}

void AssetCatalog::MountFromEnvironment()
{
    const char* envVal = std::getenv("AURORA_ASSET_LIBRARY");
    if (!envVal || !*envVal)
        return;
    std::string raw(envVal);
    std::size_t start = 0;
    while (start <= raw.size())
    {
#if defined(_WIN32)
        const std::size_t sep = raw.find(';', start);
#else
        const std::size_t sep = raw.find(':', start);
#endif
        std::string token = (sep == std::string::npos) ? raw.substr(start) : raw.substr(start, sep - start);
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front())))
            token.erase(token.begin());
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back())))
            token.pop_back();
        if (!token.empty())
        {
            std::string err;
            if (!MountLibrary(fs::u8path(token), err) && GLog)
                GLog->Warning("AssetCatalog: failed mounting AURORA_ASSET_LIBRARY '%s': %s", token.c_str(), err.c_str());
        }
        if (sep == std::string::npos)
            break;
        start = sep + 1;
    }
}

bool AssetCatalog::Reload(AssetCatalogReloadStats& stats, std::string& error)
{
    error.clear();
    stats = {};
    stats.mountedLibraries = libraries_.size();

    std::map<std::string, AssetCatalogEntry> next;
    for (const auto& lib : libraries_)
    {
        std::string libErr;
        if (!LoadLibraryEntries(lib, next, libErr))
        {
            if (error.empty())
                error = libErr;
            return false;
        }
    }

    for (const auto& [id, entry] : next)
    {
        const auto oldIt = entries_.find(id);
        if (oldIt == entries_.end())
            ++stats.added;
        else if (oldIt->second.sourceHash != entry.sourceHash ||
            oldIt->second.manifestPath != entry.manifestPath ||
            oldIt->second.estimatedVramBytes != entry.estimatedVramBytes)
            ++stats.updated;
    }
    for (const auto& [id, _] : entries_)
    {
        if (next.find(id) == next.end())
            ++stats.removed;
    }

    stats.totalAssets = next.size();
    // Keep library I/O and destruction of the old catalog outside the lock.
    std::unique_lock lock(entriesMutex_);
    entries_.swap(next);
    return true;
}

void AssetCatalog::Clear()
{
    libraries_.clear();
    std::unique_lock lock(entriesMutex_);
    entries_.clear();
}

const AssetCatalogEntry* AssetCatalog::FindById(std::string_view id) const
{
    const auto it = entries_.find(std::string(id));
    return it == entries_.end() ? nullptr : &it->second;
}

bool AssetCatalog::CopyById(std::string_view id, AssetCatalogEntry& outEntry) const
{
    std::shared_lock lock(entriesMutex_);
    const auto* found = FindById(id);
    if (!found)
        return false;
    outEntry = *found;
    return true;
}

bool AssetCatalog::Resolve(std::string_view idOrUriOrPath, AssetCatalogEntry& outEntry, std::string& error) const
{
    error.clear();
    if (idOrUriOrPath.empty())
    {
        error = "Empty asset identifier or path.";
        return false;
    }
    constexpr std::string_view kScheme = "asset://";
    const bool isUri = idOrUriOrPath.rfind(kScheme, 0) == 0;
    if (CopyById(isUri ? idOrUriOrPath.substr(kScheme.size()) : idOrUriOrPath, outEntry))
        return true;
    if (isUri)
    {
        error = "Catalog asset not found: " + std::string(idOrUriOrPath);
        return false;
    }

    std::error_code ec;
    const fs::path p = fs::u8path(std::string(idOrUriOrPath));
    if (fs::exists(p, ec))
    {
        if (fs::is_directory(p, ec))
        {
            const fs::path manifest = p / "asset.json";
            if (fs::exists(manifest, ec) && fs::is_regular_file(manifest, ec))
                return LoadAssetManifest(manifest, outEntry, error);
        }
        else if (fs::is_regular_file(p, ec))
        {
            return LoadAssetManifest(p, outEntry, error);
        }
    }

    error = "Catalog asset not found: " + std::string(idOrUriOrPath);
    return false;
}

json AssetCatalog::Summary(std::string_view biomeFilter) const
{
    const std::string biomeLower = ToLower(biomeFilter);
    std::map<std::string, std::size_t> byCategory;
    std::map<std::string, std::size_t> byBiome;
    std::map<std::string, std::size_t> byScale;
    std::size_t total = 0;

    for (const auto& [_, e] : entries_)
    {
        if (!biomeLower.empty() && !HasTagInsensitive(e.biomeTags, biomeLower))
            continue;
        ++total;
        ++byCategory[e.category];
        ++byScale[e.scaleClass];
        for (const auto& b : e.biomeTags)
            ++byBiome[b];
    }

    json libs = json::array();
    for (const auto& lib : libraries_)
        libs.push_back(lib.generic_u8string());

    return {
        {"total_assets", total},
        {"mounted_libraries", std::move(libs)},
        {"categories", byCategory},
        {"biomes", byBiome},
        {"scale_classes", byScale},
    };
}

AssetSearchResult AssetCatalog::Search(const AssetSearchQuery& q) const
{
    const std::string qLower = ToLower(q.query);
    const std::string catLower = ToLower(q.category);
    const std::string subLower = ToLower(q.subcategory);
    const std::string biomeLower = ToLower(q.biome);
    const std::string scaleLower = ToLower(q.scaleClass);
    const std::string shadingLower = ToLower(q.shadingModel);
    std::vector<std::string> reqTags;
    reqTags.reserve(q.tags.size());
    for (const auto& t : q.tags)
        reqTags.push_back(ToLower(t));

    std::vector<const AssetCatalogEntry*> matched;
    matched.reserve(entries_.size());
    for (const auto& [_, e] : entries_)
    {
        if (!catLower.empty() && ToLower(e.category) != catLower)
            continue;
        if (!subLower.empty() && ToLower(e.subcategory) != subLower)
            continue;
        if (!biomeLower.empty() && !HasTagInsensitive(e.biomeTags, biomeLower))
            continue;
        if (!scaleLower.empty() && ToLower(e.scaleClass) != scaleLower)
            continue;
        if (q.minSizeM && e.MaxDimensionM() < *q.minSizeM)
            continue;
        if (q.maxSizeM && e.MaxDimensionM() > *q.maxSizeM)
            continue;
        if (q.maxLod0Tris && e.Lod0Triangles() > *q.maxLod0Tris)
            continue;
        if (!shadingLower.empty())
        {
            const bool anyShading = std::any_of(e.materials.begin(), e.materials.end(),
                [&](const AssetMaterialSlot& m) { return ToLower(m.shadingModel) == shadingLower; });
            if (!anyShading)
                continue;
        }
        bool allTags = true;
        for (const auto& rt : reqTags)
        {
            if (!HasTagInsensitive(e.tags, rt) && !HasTagInsensitive(e.biomeTags, rt))
            {
                allTags = false;
                break;
            }
        }
        if (!allTags)
            continue;
        if (!qLower.empty())
        {
            bool textHit = ContainsInsensitive(e.id, qLower) ||
                ContainsInsensitive(e.displayName, qLower) ||
                ContainsInsensitive(e.category, qLower) ||
                ContainsInsensitive(e.subcategory, qLower);
            if (!textHit)
            {
                for (const auto& t : e.tags)
                {
                    if (ContainsInsensitive(t, qLower)) { textHit = true; break; }
                }
            }
            if (!textHit)
            {
                for (const auto& b : e.biomeTags)
                {
                    if (ContainsInsensitive(b, qLower)) { textHit = true; break; }
                }
            }
            if (!textHit)
                continue;
        }
        matched.push_back(&e);
    }

    const std::size_t limit = (std::min)(q.limit == 0 ? std::size_t{16} : q.limit, std::size_t{64});
    const std::size_t first = (std::min)(q.offset, matched.size());
    const std::size_t end = (std::min)(first + limit, matched.size());

    AssetSearchResult result;
    result.total = matched.size();
    result.offset = first;
    result.items.assign(matched.begin() + static_cast<std::ptrdiff_t>(first),
        matched.begin() + static_cast<std::ptrdiff_t>(end));
    return result;
}

json AssetCatalog::RecommendPalette(const AssetPaletteRequest& req) const
{
    const std::string biomeLower = ToLower(req.biome);
    const std::string themeLower = ToLower(req.theme);
    const std::array<float, 3> anchorLab = LinearRgbToLab(MoodAnchorRgb(req.mood));

    struct Scored
    {
        const AssetCatalogEntry* entry = nullptr;
        float score = 0.0f;
        float deltaE = 0.0f;
    };

    auto scoreEntry = [&](const AssetCatalogEntry& e) -> Scored {
        const auto lab = LinearRgbToLab(e.metrics.averageAlbedoLinear);
        const float de = DeltaE76(lab, anchorLab);
        float score = de;
        if (!biomeLower.empty())
            score += HasTagInsensitive(e.biomeTags, biomeLower) ? -25.0f : 35.0f;
        if (!themeLower.empty())
        {
            const bool hit = ContainsInsensitive(e.id, themeLower) ||
                ContainsInsensitive(e.displayName, themeLower) ||
                HasTagInsensitive(e.tags, themeLower) ||
                HasTagInsensitive(e.biomeTags, themeLower);
            score += hit ? -15.0f : 0.0f;
        }
        if (req.targetAlbedoRange)
        {
            const float lum = RelativeLuminance(e.metrics.averageAlbedoLinear);
            if (lum < (*req.targetAlbedoRange)[0])
                score += ((*req.targetAlbedoRange)[0] - lum) * 80.0f;
            else if (lum > (*req.targetAlbedoRange)[1])
                score += (lum - (*req.targetAlbedoRange)[1]) * 80.0f;
        }
        return Scored{&e, score, de};
    };

    auto pickBucket = [&](const auto& predicate, std::size_t quota) -> json {
        std::vector<Scored> candidates;
        for (const auto& [_, e] : entries_)
        {
            if (predicate(e))
                candidates.push_back(scoreEntry(e));
        }
        std::sort(candidates.begin(), candidates.end(), [](const Scored& a, const Scored& b) {
            if (std::fabs(a.score - b.score) > 1e-4f)
                return a.score < b.score;
            return a.entry->id < b.entry->id;
        });
        json out = json::array();
        const std::size_t take = (std::min)(quota, candidates.size());
        for (std::size_t i = 0; i < take; ++i)
        {
            json card = EntryToSummaryJson(*candidates[i].entry);
            card["palette_delta_e"] = std::round(candidates[i].deltaE * 100.0f) / 100.0f;
            out.push_back(std::move(card));
        }
        return out;
    };

    auto isCat = [](const AssetCatalogEntry& e, std::string_view c) { return ToLower(e.category) == c; };
    auto isSub = [](const AssetCatalogEntry& e, std::string_view s) { return ToLower(e.subcategory) == s; };

    return {
        {"biome", req.biome},
        {"theme", req.theme},
        {"mood", req.mood.empty() ? "neutral" : req.mood},
        {"terrain_surfaces", pickBucket([&](const AssetCatalogEntry& e) {
            return isCat(e, "surface_material") || isCat(e, "terrain_surface");
        }, req.terrainSurfaces)},
        {"hero_trees", pickBucket([&](const AssetCatalogEntry& e) {
            return isCat(e, "tree") || (isCat(e, "foliage") && (isSub(e, "tree") || e.MaxDimensionM() >= 3.0f));
        }, req.heroTrees)},
        {"shrubs", pickBucket([&](const AssetCatalogEntry& e) {
            return isCat(e, "shrub") || isCat(e, "bush") ||
                (isCat(e, "foliage") && !isSub(e, "tree") && e.MaxDimensionM() < 3.0f);
        }, req.shrubs)},
        {"large_rocks", pickBucket([&](const AssetCatalogEntry& e) {
            return isCat(e, "rock") && e.MaxDimensionM() >= 3.0f;
        }, req.largeRocks)},
        {"medium_rocks", pickBucket([&](const AssetCatalogEntry& e) {
            return isCat(e, "rock") && e.MaxDimensionM() >= 0.8f && e.MaxDimensionM() < 3.0f;
        }, req.mediumRocks)},
        {"small_debris", pickBucket([&](const AssetCatalogEntry& e) {
            return isCat(e, "debris") || isCat(e, "ground_cover") ||
                (isCat(e, "rock") && e.MaxDimensionM() < 0.8f);
        }, req.smallDebris)},
    };
}

json AssetCatalog::EntryToSummaryJson(const AssetCatalogEntry& entry)
{
    const double vramMb = std::round((static_cast<double>(entry.estimatedVramBytes) / (1024.0 * 1024.0)) * 100.0) / 100.0;
    return {
        {"id", entry.id},
        {"display_name", entry.displayName},
        {"category", entry.category},
        {"subcategory", entry.subcategory},
        {"scale_class", entry.scaleClass},
        {"dimensions_m", entry.metrics.dimensionsM},
        {"lod_count", entry.lods.size()},
        {"lod0_tris", entry.Lod0Triangles()},
        {"recommended_sink_m", entry.metrics.recommendedSinkM},
        {"biome_tags", entry.biomeTags},
        {"tags", entry.tags},
        {"vram_mb", vramMb},
    };
}

json AssetCatalog::EntryToDetailJson(const AssetCatalogEntry& entry)
{
    json doc = SerializeAssetManifest(entry);
    doc["estimated_vram_bytes"] = entry.estimatedVramBytes;
    if (!entry.manifestPath.empty())
        doc["manifest_path"] = entry.manifestPath.generic_u8string();
    if (!entry.previewContactSheet.empty())
        doc["preview_sheet_path"] = entry.ResolveAssetFile(entry.previewContactSheet).generic_u8string();
    return doc;
}

} // namespace Aurora
