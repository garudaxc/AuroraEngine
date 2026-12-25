#include "SourceLoader.h"

#include "Resource/GltfStaticScene.h"
#include "stb/stb_image.h"
#include "tinygltf/json.hpp"
#include "ufbx.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

namespace Aurora::Ingest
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

std::string LowerExt(const fs::path& p)
{
    return ToLower(p.extension().u8string());
}

bool IsModelExtension(const std::string& ext)
{
    return ext == ".glb" || ext == ".gltf" || ext == ".fbx";
}

bool IsImageExtension(const std::string& ext)
{
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" ||
        ext == ".bmp" || ext == ".psd";
}

// Compact FIPS 180-4 SHA-256 implementation (zero external dependency).
class Sha256
{
public:
    Sha256() { Reset(); }

    void Reset()
    {
        state_[0] = 0x6a09e667u; state_[1] = 0xbb67ae85u;
        state_[2] = 0x3c6ef372u; state_[3] = 0xa54ff53au;
        state_[4] = 0x510e527fu; state_[5] = 0x9b05688cu;
        state_[6] = 0x1f83d9abu; state_[7] = 0x5be0cd19u;
        bitLen_ = 0;
        bufLen_ = 0;
    }

    void Update(const std::uint8_t* data, std::size_t len)
    {
        for (std::size_t i = 0; i < len; ++i)
        {
            buf_[bufLen_++] = data[i];
            if (bufLen_ == 64u)
            {
                Transform(buf_);
                bitLen_ += 512u;
                bufLen_ = 0;
            }
        }
    }

    void UpdateString(std::string_view s)
    {
        Update(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
    }

    std::string FinalHex()
    {
        std::size_t i = bufLen_;
        buf_[i++] = 0x80u;
        if (i > 56u)
        {
            while (i < 64u) buf_[i++] = 0u;
            Transform(buf_);
            i = 0;
        }
        while (i < 56u) buf_[i++] = 0u;

        bitLen_ += static_cast<std::uint64_t>(bufLen_) * 8u;
        for (int b = 7; b >= 0; --b)
            buf_[56 + (7 - b)] = static_cast<std::uint8_t>((bitLen_ >> (b * 8)) & 0xFFu);
        Transform(buf_);

        std::ostringstream oss;
        oss << std::hex << std::setfill('0');
        for (std::uint32_t w : state_)
            oss << std::setw(8) << w;
        return oss.str();
    }

private:
    static std::uint32_t Rotr(std::uint32_t x, std::uint32_t n) { return (x >> n) | (x << (32u - n)); }

    void Transform(const std::uint8_t block[64])
    {
        static constexpr std::uint32_t k[64] = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
        };
        std::uint32_t w[64]{};
        for (int i = 0; i < 16; ++i)
        {
            w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i)
        {
            const std::uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        std::uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (int i = 0; i < 64; ++i)
        {
            const std::uint32_t S1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + S1 + ch + k[i] + w[i];
            const std::uint32_t S0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = S0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
        state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
    }

    std::uint32_t state_[8]{};
    std::uint64_t bitLen_ = 0;
    std::uint8_t buf_[64]{};
    std::size_t bufLen_ = 0;
};

int DetectAuthoredLodIndex(const std::string& name)
{
    const std::string lower = ToLower(name);
    const std::size_t pos = lower.rfind("lod");
    if (pos == std::string::npos || pos + 3 >= lower.size())
        return -1;
    if (pos > 0 && std::isalnum(static_cast<unsigned char>(lower[pos - 1])))
        return -1;
    std::size_t idx = pos + 3;
    if (idx < lower.size() && (lower[idx] == '_' || lower[idx] == '-'))
        ++idx;
    if (idx >= lower.size() || !std::isdigit(static_cast<unsigned char>(lower[idx])))
        return -1;
    int level = 0;
    while (idx < lower.size() && std::isdigit(static_cast<unsigned char>(lower[idx])))
    {
        level = level * 10 + (lower[idx] - '0');
        ++idx;
    }
    if (idx < lower.size() && std::isalnum(static_cast<unsigned char>(lower[idx])))
        return -1;
    return (level >= 0 && level < static_cast<int>(kAuroraMeshMaxLods)) ? level : -1;
}

enum class TextureChannelMatch
{
    None = 0,
    Albedo,
    NormalGl,
    NormalDx,
    Orm,
    Roughness,
    Glossiness,
    Metallic,
    Ao,
    Opacity,
    Emissive,
    Height,
};

std::vector<std::string> SplitTokens(const std::string& stem)
{
    std::vector<std::string> tokens;
    std::string cur;
    for (unsigned char c : stem)
    {
        if (std::isalnum(c))
        {
            cur.push_back(static_cast<char>(std::tolower(c)));
        }
        else if (!cur.empty())
        {
            tokens.push_back(std::move(cur));
            cur.clear();
        }
    }
    if (!cur.empty())
        tokens.push_back(std::move(cur));
    return tokens;
}

TextureChannelMatch ClassifyTextureFilename(const fs::path& filePath)
{
    const std::string stem = ToLower(filePath.stem().u8string());
    const auto tokens = SplitTokens(stem);
    if (tokens.empty())
        return TextureChannelMatch::None;

    // Check compound two-token endings first (e.g. normal_dx, base_color, ambient_occlusion).
    if (tokens.size() >= 2)
    {
        const std::string pair = tokens[tokens.size() - 2] + "_" + tokens.back();
        if (pair == "normal_dx" || pair == "norm_dx" || pair == "nrm_dx")
            return TextureChannelMatch::NormalDx;
        if (pair == "normal_gl" || pair == "norm_gl" || pair == "nrm_gl" || pair == "normal_ogl")
            return TextureChannelMatch::NormalGl;
        if (pair == "base_color" || pair == "base_colour")
            return TextureChannelMatch::Albedo;
        if (pair == "ambient_occlusion")
            return TextureChannelMatch::Ao;
        if (pair == "metallic_roughness" || pair == "roughness_metallic")
            return TextureChannelMatch::Orm;
    }

    // Check trailing token, and fallback to scanning tokens from back to front for resolution tags like _2K / _4K.
    for (std::size_t offset = 0; offset < (std::min)(tokens.size(), std::size_t{2}); ++offset)
    {
        const std::string& tok = tokens[tokens.size() - 1 - offset];
        if (tok == "1k" || tok == "2k" || tok == "4k" || tok == "8k" || tok == "512" || tok == "1024" || tok == "2048" || tok == "4096")
            continue;
        if (tok == "albedo" || tok == "basecolor" || tok == "diffuse" || tok == "diff" || tok == "color" || tok == "col" || tok == "bc")
            return TextureChannelMatch::Albedo;
        if (tok == "normaldx" || tok == "nrmdx" || tok == "dxnormal")
            return TextureChannelMatch::NormalDx;
        if (tok == "normalgl" || tok == "nrmgl" || tok == "normal" || tok == "norm" || tok == "nrm")
            return TextureChannelMatch::NormalGl;
        if (tok == "orm" || tok == "arm" || tok == "rma" || tok == "metallicroughness")
            return TextureChannelMatch::Orm;
        if (tok == "roughness" || tok == "rough" || tok == "rgh")
            return TextureChannelMatch::Roughness;
        if (tok == "glossiness" || tok == "gloss")
            return TextureChannelMatch::Glossiness;
        if (tok == "metallic" || tok == "metalness" || tok == "metal" || tok == "met")
            return TextureChannelMatch::Metallic;
        if (tok == "ao" || tok == "occlusion" || tok == "occ" || tok == "ambientocclusion")
            return TextureChannelMatch::Ao;
        if (tok == "opacity" || tok == "alpha" || tok == "mask" || tok == "cutout")
            return TextureChannelMatch::Opacity;
        if (tok == "emissive" || tok == "emission" || tok == "emit")
            return TextureChannelMatch::Emissive;
        if (tok == "height" || tok == "displacement" || tok == "disp")
            return TextureChannelMatch::Height;
    }
    return TextureChannelMatch::None;
}

std::vector<fs::path> CollectCandidateTextureFiles(const fs::path& assetDir)
{
    std::vector<fs::path> files;
    std::error_code ec;
    auto scanDir = [&](const fs::path& dir) {
        if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec))
            return;
        for (const auto& entry : fs::directory_iterator(dir, ec))
        {
            if (!entry.is_regular_file(ec))
                continue;
            const std::string ext = LowerExt(entry.path());
            if (IsImageExtension(ext))
                files.push_back(entry.path());
        }
    };
    scanDir(assetDir);
    scanDir(assetDir / "textures");
    scanDir(assetDir / "Textures");
    std::sort(files.begin(), files.end());
    return files;
}

void ApplyDirectoryTexturesToMaterial(const std::vector<fs::path>& candidates, SourceMaterial& mat,
    std::vector<fs::path>& usedFiles, std::vector<std::string>& warnings)
{
    for (const auto& file : candidates)
    {
        const TextureChannelMatch ch = ClassifyTextureFilename(file);
        if (ch == TextureChannelMatch::None)
            continue;

        auto loadInto = [&](SourceImage& dst) -> bool {
            if (dst.IsValid())
                return false;
            std::string imgErr;
            if (!LoadImageFileRgba8(file, dst, imgErr))
            {
                warnings.push_back("Failed loading texture '" + file.u8string() + "': " + imgErr);
                return false;
            }
            usedFiles.push_back(file);
            return true;
        };

        switch (ch)
        {
        case TextureChannelMatch::Albedo: loadInto(mat.albedo); break;
        case TextureChannelMatch::NormalGl:
            if (loadInto(mat.normal))
                mat.normalIsDirectX = false;
            break;
        case TextureChannelMatch::NormalDx:
            if (loadInto(mat.normal))
                mat.normalIsDirectX = true;
            break;
        case TextureChannelMatch::Orm: loadInto(mat.orm); break;
        case TextureChannelMatch::Roughness:
            if (loadInto(mat.roughness))
                mat.roughnessIsGloss = false;
            break;
        case TextureChannelMatch::Glossiness:
            if (loadInto(mat.roughness))
                mat.roughnessIsGloss = true;
            break;
        case TextureChannelMatch::Metallic: loadInto(mat.metallic); break;
        case TextureChannelMatch::Ao: loadInto(mat.ao); break;
        case TextureChannelMatch::Opacity:
            if (loadInto(mat.opacity))
            {
                if (mat.alphaMode == "opaque")
                    mat.alphaMode = "mask";
            }
            break;
        case TextureChannelMatch::Emissive: loadInto(mat.emissive); break;
        case TextureChannelMatch::Height: loadInto(mat.height); break;
        default: break;
        }
    }
    // If no metallic texture is supplied and metallicFactor was left at default 1.0 for a non-metallic scan,
    // keep dielectric metallicFactor = 0.0 unless a metallic or ORM map is present.
    if (!mat.metallic.IsValid() && !mat.orm.IsValid() && mat.metallicFactor == 1.0f)
        mat.metallicFactor = 0.0f;
}

void LoadSidecarMetadata(const fs::path& assetDir, const std::string& modelStem,
    SourceAsset& asset, std::vector<fs::path>& trackedFiles, std::vector<std::string>& warnings)
{
    std::error_code ec;
    std::vector<fs::path> candidates;
    if (!modelStem.empty())
        candidates.push_back(assetDir / (modelStem + ".meta.json"));
    candidates.push_back(assetDir / "meta.json");

    fs::path metaPath;
    for (const auto& c : candidates)
    {
        if (fs::exists(c, ec) && fs::is_regular_file(c, ec))
        {
            metaPath = c;
            break;
        }
    }
    if (metaPath.empty())
        return;

    std::ifstream in(metaPath, std::ios::binary);
    if (!in)
        return;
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
    json doc = json::parse(text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object())
    {
        warnings.push_back("Ignoring malformed sidecar metadata: " + metaPath.u8string());
        return;
    }
    trackedFiles.push_back(metaPath);

    if (doc.contains("id") && doc["id"].is_string() && !doc["id"].get<std::string>().empty())
        asset.id = SanitizeAssetId(doc["id"].get<std::string>());
    if (doc.contains("display_name") && doc["display_name"].is_string())
        asset.displayName = doc["display_name"].get<std::string>();
    if (doc.contains("category") && doc["category"].is_string())
        asset.category = ToLower(doc["category"].get<std::string>());
    if (doc.contains("subcategory") && doc["subcategory"].is_string())
        asset.subcategory = ToLower(doc["subcategory"].get<std::string>());
    if (doc.contains("biome_tags") && doc["biome_tags"].is_array())
    {
        for (const auto& t : doc["biome_tags"])
            if (t.is_string()) asset.biomeTags.push_back(ToLower(t.get<std::string>()));
    }
    if (doc.contains("tags") && doc["tags"].is_array())
    {
        for (const auto& t : doc["tags"])
            if (t.is_string()) asset.tags.push_back(ToLower(t.get<std::string>()));
    }
    if (doc.contains("double_sided") && doc["double_sided"].is_boolean())
    {
        asset.hasCustomDoubleSided = true;
        asset.customDoubleSided = doc["double_sided"].get<bool>();
    }
    if (doc.contains("shading_model") && doc["shading_model"].is_string())
        asset.customShadingModel = doc["shading_model"].get<std::string>();
    if (doc.contains("physical_tile_size_m") && doc["physical_tile_size_m"].is_array() &&
        doc["physical_tile_size_m"].size() == 2)
    {
        asset.physicalTileSizeM = {
            doc["physical_tile_size_m"][0].get<float>(),
            doc["physical_tile_size_m"][1].get<float>(),
        };
    }
    if (doc.contains("alpha_mode") && doc["alpha_mode"].is_string())
    {
        const std::string mode = ToLower(doc["alpha_mode"].get<std::string>());
        for (auto& m : asset.materials)
            m.alphaMode = mode;
    }
    if (doc.contains("alpha_cutoff") && doc["alpha_cutoff"].is_number())
    {
        const float cutoff = doc["alpha_cutoff"].get<float>();
        for (auto& m : asset.materials)
            m.alphaCutoff = cutoff;
    }
}

bool LoadUfbxTexture(const ufbx_texture* tex, const fs::path& fbxDir, SourceImage& outImage,
    std::vector<fs::path>& usedFiles)
{
    if (!tex)
        return false;
    if (tex->content.size > 0 && tex->content.data)
    {
        int w = 0, h = 0, ch = 0;
        stbi_uc* pixels = stbi_load_from_memory(
            static_cast<const stbi_uc*>(tex->content.data),
            static_cast<int>(tex->content.size), &w, &h, &ch, 4);
        if (pixels && w > 0 && h > 0)
        {
            outImage.width = w;
            outImage.height = h;
            outImage.rgba.assign(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
            stbi_image_free(pixels);
            return true;
        }
        if (pixels)
            stbi_image_free(pixels);
    }

    std::vector<fs::path> attempts;
    if (tex->relative_filename.length > 0)
    {
        const fs::path rel = fs::u8path(std::string(tex->relative_filename.data, tex->relative_filename.length));
        attempts.push_back(fbxDir / rel);
        attempts.push_back(fbxDir / rel.filename());
        attempts.push_back(fbxDir / "textures" / rel.filename());
    }
    if (tex->filename.length > 0)
    {
        const fs::path raw = fs::u8path(std::string(tex->filename.data, tex->filename.length));
        attempts.push_back(raw);
        attempts.push_back(fbxDir / raw.filename());
        attempts.push_back(fbxDir / "textures" / raw.filename());
    }

    std::error_code ec;
    for (const auto& p : attempts)
    {
        if (fs::exists(p, ec) && fs::is_regular_file(p, ec))
        {
            std::string err;
            if (LoadImageFileRgba8(p, outImage, err))
            {
                usedFiles.push_back(p);
                return true;
            }
        }
    }
    return false;
}

bool LoadGltfSource(const fs::path& modelPath, SourceAsset& outAsset,
    std::vector<fs::path>& trackedFiles, std::vector<std::string>& warnings, std::string& error)
{
    GltfStaticScene scene;
    if (!LoadGltfStaticScene(modelPath, scene, error))
        return false;
    trackedFiles.push_back(modelPath);

    outAsset.sourceKind = (LowerExt(modelPath) == ".glb") ? "glb" : "gltf";
    outAsset.materials.reserve((std::max)(std::size_t{1}, scene.materials.size()));
    if (scene.materials.empty())
    {
        SourceMaterial defMat;
        defMat.slot = "default";
        defMat.metallicFactor = 0.0f;
        defMat.roughnessFactor = 0.5f;
        outAsset.materials.push_back(std::move(defMat));
    }
    else
    {
        auto copyImg = [&](int idx) -> SourceImage {
            if (idx < 0 || static_cast<std::size_t>(idx) >= scene.images.size())
                return {};
            SourceImage img;
            img.width = scene.images[static_cast<std::size_t>(idx)].width;
            img.height = scene.images[static_cast<std::size_t>(idx)].height;
            img.rgba = scene.images[static_cast<std::size_t>(idx)].rgba;
            return img;
        };

        for (std::size_t i = 0; i < scene.materials.size(); ++i)
        {
            const auto& m = scene.materials[i];
            SourceMaterial sm;
            sm.slot = m.name.empty() ? ("mat_" + std::to_string(i)) : SanitizeAssetId(m.name);
            sm.alphaMode = (m.alphaMode == GltfAlphaMode::Mask) ? "mask"
                : (m.alphaMode == GltfAlphaMode::Blend ? "blend" : "opaque");
            sm.alphaCutoff = m.alphaCutoff;
            sm.doubleSided = m.doubleSided;
            sm.normalScale = m.normalScale;
            sm.occlusionStrength = m.occlusionStrength;
            sm.baseColorFactor = m.baseColorFactor;
            sm.metallicFactor = m.metallicFactor;
            sm.roughnessFactor = m.roughnessFactor;
            sm.emissiveFactor = m.emissiveFactor;
            sm.albedo = copyImg(m.baseColorImage);
            sm.normal = copyImg(m.normalImage);
            sm.normalIsDirectX = false; // glTF spec mandates OpenGL (+Y up) tangent normals.
            sm.orm = copyImg(m.metallicRoughnessImage);
            sm.ao = copyImg(m.occlusionImage);
            sm.emissive = copyImg(m.emissiveImage);
            outAsset.materials.push_back(std::move(sm));
        }
    }

    // Group submeshes by authored LOD suffix if present (e.g. Rock_LOD0, Rock_LOD1).
    std::map<int, std::vector<const GltfStaticSubMesh*>> lodGroups;
    bool hasAuthoredLods = false;
    for (const auto& sm : scene.subMeshes)
    {
        int lvl = DetectAuthoredLodIndex(sm.nodeName);
        if (lvl < 0)
            lvl = DetectAuthoredLodIndex(sm.name);
        if (lvl >= 0)
            hasAuthoredLods = true;
        lodGroups[lvl < 0 ? 0 : lvl].push_back(&sm);
    }

    if (!hasAuthoredLods || lodGroups.size() <= 1)
    {
        SourceMeshLod lod0;
        lod0.vertices = std::move(scene.vertices);
        lod0.indices = std::move(scene.indices);
        for (const auto& sm : scene.subMeshes)
        {
            lod0.subMeshes.push_back(SourceSubMesh{
                sm.firstIndex, sm.indexCount,
                sm.materialIndex >= 0 ? static_cast<std::uint32_t>(sm.materialIndex) : 0u,
            });
        }
        outAsset.lods.push_back(std::move(lod0));
    }
    else
    {
        for (const auto& [_, subList] : lodGroups)
        {
            SourceMeshLod lod;
            lod.vertices = scene.vertices;
            for (const auto* sm : subList)
            {
                const std::uint32_t start = static_cast<std::uint32_t>(lod.indices.size());
                const std::size_t end = (std::min)(scene.indices.size(),
                    static_cast<std::size_t>(sm->firstIndex) + static_cast<std::size_t>(sm->indexCount));
                lod.indices.insert(lod.indices.end(),
                    scene.indices.begin() + static_cast<std::ptrdiff_t>(sm->firstIndex),
                    scene.indices.begin() + static_cast<std::ptrdiff_t>(end));
                lod.subMeshes.push_back(SourceSubMesh{
                    start, static_cast<std::uint32_t>(lod.indices.size() - start),
                    sm->materialIndex >= 0 ? static_cast<std::uint32_t>(sm->materialIndex) : 0u,
                });
            }
            if (!lod.indices.empty())
                outAsset.lods.push_back(std::move(lod));
        }
    }

    // If a glTF references external textures in the same directory that weren't packed, fill only missing slots when single material.
    if (outAsset.materials.size() == 1 && !outAsset.materials[0].albedo.IsValid() && !outAsset.materials[0].normal.IsValid())
    {
        const auto candidates = CollectCandidateTextureFiles(modelPath.parent_path());
        if (!candidates.empty())
            ApplyDirectoryTexturesToMaterial(candidates, outAsset.materials[0], trackedFiles, warnings);
    }
    return true;
}

bool LoadFbxSource(const fs::path& modelPath, SourceAsset& outAsset,
    std::vector<fs::path>& trackedFiles, std::vector<std::string>& warnings, std::string& error)
{
    ufbx_load_opts opts{};
    opts.file_format = UFBX_FILE_FORMAT_FBX;
    opts.target_axes = ufbx_axes_right_handed_z_up;
    opts.target_unit_meters = 1.0;
    opts.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
    opts.generate_missing_normals = true;
    opts.use_blender_pbr_material = true;
    opts.ignore_animation = true;
    opts.ignore_embedded = false;
    opts.index_error_handling = UFBX_INDEX_ERROR_HANDLING_NO_INDEX;

    ufbx_error loadErr{};
    const std::string utf8 = modelPath.u8string();
    std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> scene(
        ufbx_load_file(utf8.c_str(), &opts, &loadErr), &ufbx_free_scene);
    if (!scene)
    {
        char buf[1024]{};
        ufbx_format_error(buf, sizeof(buf), &loadErr);
        error = std::string("ufbx failed loading FBX: ") + buf;
        return false;
    }
    trackedFiles.push_back(modelPath);
    outAsset.sourceKind = "fbx";

    const fs::path fbxDir = modelPath.parent_path();
    std::unordered_map<const ufbx_material*, std::uint32_t> matIndexMap;
    for (const ufbx_material* mat : scene->materials)
    {
        const std::uint32_t slotIdx = static_cast<std::uint32_t>(outAsset.materials.size());
        matIndexMap[mat] = slotIdx;

        SourceMaterial sm;
        const std::string matName(mat->name.data, mat->name.length);
        sm.slot = matName.empty() ? ("mat_" + std::to_string(slotIdx)) : SanitizeAssetId(matName);

        if (mat->pbr.base_color.has_value)
        {
            sm.baseColorFactor[0] = static_cast<float>(mat->pbr.base_color.value_vec4.x);
            sm.baseColorFactor[1] = static_cast<float>(mat->pbr.base_color.value_vec4.y);
            sm.baseColorFactor[2] = static_cast<float>(mat->pbr.base_color.value_vec4.z);
        }
        else if (mat->fbx.diffuse_color.has_value)
        {
            sm.baseColorFactor[0] = static_cast<float>(mat->fbx.diffuse_color.value_vec3.x);
            sm.baseColorFactor[1] = static_cast<float>(mat->fbx.diffuse_color.value_vec3.y);
            sm.baseColorFactor[2] = static_cast<float>(mat->fbx.diffuse_color.value_vec3.z);
        }
        if (mat->pbr.roughness.has_value)
            sm.roughnessFactor = std::clamp(static_cast<float>(mat->pbr.roughness.value_real), 0.04f, 1.0f);
        else
            sm.roughnessFactor = 0.7f;
        if (mat->pbr.metalness.has_value)
            sm.metallicFactor = std::clamp(static_cast<float>(mat->pbr.metalness.value_real), 0.0f, 1.0f);
        else
            sm.metallicFactor = 0.0f;

        if (!LoadUfbxTexture(mat->pbr.base_color.texture, fbxDir, sm.albedo, trackedFiles))
            LoadUfbxTexture(mat->fbx.diffuse_color.texture, fbxDir, sm.albedo, trackedFiles);
        if (!LoadUfbxTexture(mat->pbr.normal_map.texture, fbxDir, sm.normal, trackedFiles))
            LoadUfbxTexture(mat->fbx.normal_map.texture, fbxDir, sm.normal, trackedFiles);
        LoadUfbxTexture(mat->pbr.roughness.texture, fbxDir, sm.roughness, trackedFiles);
        LoadUfbxTexture(mat->pbr.metalness.texture, fbxDir, sm.metallic, trackedFiles);
        LoadUfbxTexture(mat->pbr.ambient_occlusion.texture, fbxDir, sm.ao, trackedFiles);
        if (LoadUfbxTexture(mat->pbr.opacity.texture, fbxDir, sm.opacity, trackedFiles) ||
            LoadUfbxTexture(mat->fbx.transparency_color.texture, fbxDir, sm.opacity, trackedFiles))
        {
            sm.alphaMode = "mask";
        }
        LoadUfbxTexture(mat->pbr.emission_color.texture, fbxDir, sm.emissive, trackedFiles);

        outAsset.materials.push_back(std::move(sm));
    }

    if (outAsset.materials.empty())
    {
        SourceMaterial defMat;
        defMat.slot = "default";
        defMat.metallicFactor = 0.0f;
        defMat.roughnessFactor = 0.7f;
        outAsset.materials.push_back(std::move(defMat));
    }

    // Match sidecar texture files in the FBX directory (and textures/ subdir) for unbound channels.
    const auto candidateTextures = CollectCandidateTextureFiles(fbxDir);
    if (!candidateTextures.empty())
    {
        if (outAsset.materials.size() == 1)
        {
            ApplyDirectoryTexturesToMaterial(candidateTextures, outAsset.materials[0], trackedFiles, warnings);
        }
        else
        {
            const std::string modelStemLower = ToLower(modelPath.stem().u8string());
            for (auto& sm : outAsset.materials)
            {
                std::vector<fs::path> slotMatches;
                for (const auto& f : candidateTextures)
                {
                    if (ToLower(f.stem().u8string()).find(sm.slot) != std::string::npos)
                        slotMatches.push_back(f);
                }
                if (!slotMatches.empty())
                {
                    ApplyDirectoryTexturesToMaterial(slotMatches, sm, trackedFiles, warnings);
                }
                else if (!sm.albedo.IsValid() && !sm.normal.IsValid())
                {
                    // Fallback: match textures prefixed with the FBX filename stem, or shared directory textures.
                    std::vector<fs::path> modelMatches;
                    for (const auto& f : candidateTextures)
                    {
                        if (!modelStemLower.empty() && ToLower(f.stem().u8string()).find(modelStemLower) != std::string::npos)
                            modelMatches.push_back(f);
                    }
                    ApplyDirectoryTexturesToMaterial(!modelMatches.empty() ? modelMatches : candidateTextures,
                        sm, trackedFiles, warnings);
                }
            }
        }
    }

    // Extract geometry grouped by optional _LODn suffix.
    std::map<int, SourceMeshLod> lodMap;
    std::vector<std::uint32_t> triIndices;

    for (const ufbx_node* node : scene->nodes)
    {
        if (node->is_root || !node->mesh)
            continue;
        const ufbx_mesh* mesh = node->mesh;
        const std::string nodeName(node->name.data, node->name.length);
        const std::string meshName(mesh->name.data, mesh->name.length);
        int lodLevel = DetectAuthoredLodIndex(nodeName);
        if (lodLevel < 0)
            lodLevel = DetectAuthoredLodIndex(meshName);
        if (lodLevel < 0)
            lodLevel = 0;

        SourceMeshLod& targetLod = lodMap[lodLevel];
        const ufbx_matrix geomToWorld = node->geometry_to_world;
        const ufbx_matrix normalToWorld = ufbx_matrix_for_normals(&geomToWorld);
        const bool flipWinding = ufbx_matrix_determinant(&geomToWorld) < 0.0;

        auto emitFaces = [&](const ufbx_uint32_list& faceIndices, std::uint32_t matSlot) {
            const std::uint32_t startIndex = static_cast<std::uint32_t>(targetLod.indices.size());
            for (std::size_t fi = 0; fi < faceIndices.count; ++fi)
            {
                const ufbx_face face = mesh->faces[faceIndices.data[fi]];
                if (face.num_indices < 3)
                    continue;
                const std::size_t maxTris = face.num_indices - 2;
                triIndices.resize(maxTris * 3);
                const std::size_t numTris = ufbx_triangulate_face(triIndices.data(), triIndices.size(), mesh, face);
                for (std::size_t t = 0; t < numTris; ++t)
                {
                    std::uint32_t corners[3] = {
                        triIndices[t * 3 + 0],
                        triIndices[t * 3 + (flipWinding ? 2 : 1)],
                        triIndices[t * 3 + (flipWinding ? 1 : 2)],
                    };
                    for (std::uint32_t cIdx : corners)
                    {
                        GltfStaticVertex v{};
                        const ufbx_vec3 p = ufbx_transform_position(&geomToWorld, ufbx_get_vertex_vec3(&mesh->vertex_position, cIdx));
                        v.position = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
                        if (mesh->vertex_normal.exists)
                        {
                            ufbx_vec3 n = ufbx_transform_direction(&normalToWorld, ufbx_get_vertex_vec3(&mesh->vertex_normal, cIdx));
                            const double len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
                            if (len > 1e-8) { n.x /= len; n.y /= len; n.z /= len; }
                            v.normal = {static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)};
                        }
                        if (mesh->vertex_uv.exists)
                        {
                            const ufbx_vec2 uv = ufbx_get_vertex_vec2(&mesh->vertex_uv, cIdx);
                            // Convert FBX bottom-left UV origin into .mesh / glTF top-left UV convention.
                            v.uv0 = {static_cast<float>(uv.x), 1.0f - static_cast<float>(uv.y)};
                        }
                        targetLod.indices.push_back(static_cast<std::uint32_t>(targetLod.vertices.size()));
                        targetLod.vertices.push_back(v);
                    }
                }
            }
            const std::uint32_t emitted = static_cast<std::uint32_t>(targetLod.indices.size()) - startIndex;
            if (emitted >= 3)
                targetLod.subMeshes.push_back(SourceSubMesh{startIndex, emitted, matSlot});
        };

        if (mesh->material_parts.count > 0)
        {
            for (const ufbx_mesh_part& part : mesh->material_parts)
            {
                std::uint32_t matSlot = 0u;
                if (part.index < mesh->materials.count)
                {
                    if (const auto it = matIndexMap.find(mesh->materials[part.index]); it != matIndexMap.end())
                        matSlot = it->second;
                }
                emitFaces(part.face_indices, matSlot);
            }
        }
        else
        {
            std::vector<std::uint32_t> allFaces(mesh->faces.count);
            for (std::uint32_t i = 0; i < mesh->faces.count; ++i)
                allFaces[i] = i;
            ufbx_uint32_list list{allFaces.data(), allFaces.size()};
            emitFaces(list, 0u);
        }
    }

    for (auto& [_, lod] : lodMap)
    {
        if (!lod.indices.empty())
            outAsset.lods.push_back(std::move(lod));
    }
    if (outAsset.lods.empty())
    {
        error = "FBX file contains no triangle meshes: " + modelPath.u8string();
        return false;
    }
    return true;
}

std::string InferCategoryFromName(const std::string& id)
{
    if (id.find("rock") != std::string::npos || id.find("boulder") != std::string::npos ||
        id.find("cliff") != std::string::npos || id.find("stone") != std::string::npos)
        return "rock";
    if (id.find("tree") != std::string::npos || id.find("pine") != std::string::npos ||
        id.find("spruce") != std::string::npos || id.find("oak") != std::string::npos ||
        id.find("birch") != std::string::npos)
        return "tree";
    if (id.find("shrub") != std::string::npos || id.find("bush") != std::string::npos ||
        id.find("fern") != std::string::npos || id.find("grass") != std::string::npos ||
        id.find("leaf") != std::string::npos || id.find("foliage") != std::string::npos)
        return "foliage";
    if (id.find("debris") != std::string::npos || id.find("twig") != std::string::npos ||
        id.find("pebble") != std::string::npos)
        return "debris";
    return "prop";
}

} // namespace

std::string SanitizeAssetId(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    bool prevUnderscore = true;
    for (unsigned char c : raw)
    {
        if (std::isalnum(c))
        {
            out.push_back(static_cast<char>(std::tolower(c)));
            prevUnderscore = false;
        }
        else if (!prevUnderscore)
        {
            out.push_back('_');
            prevUnderscore = true;
        }
    }
    while (!out.empty() && out.back() == '_')
        out.pop_back();
    return out.empty() ? "asset" : out;
}

std::string ComputeFilesSha256(const std::vector<fs::path>& files)
{
    std::vector<fs::path> sorted;
    sorted.reserve(files.size());
    std::error_code ec;
    for (const auto& f : files)
    {
        if (!f.empty() && fs::exists(f, ec) && fs::is_regular_file(f, ec))
            sorted.push_back(fs::weakly_canonical(f, ec));
    }
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

    Sha256 sha;
    std::vector<std::uint8_t> chunk(65536u);
    for (const auto& f : sorted)
    {
        sha.UpdateString(ToLower(f.filename().u8string()));
        const std::uint8_t sep = 0;
        sha.Update(&sep, 1);
        std::ifstream in(f, std::ios::binary);
        while (in)
        {
            in.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
            const std::streamsize got = in.gcount();
            if (got > 0)
                sha.Update(chunk.data(), static_cast<std::size_t>(got));
        }
    }
    return "sha256:" + sha.FinalHex();
}

bool LoadImageFileRgba8(const fs::path& path, SourceImage& outImage, std::string& error)
{
    error.clear();
    outImage = {};
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
    {
        error = "Cannot open image: " + path.u8string();
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size <= 0)
    {
        error = "Empty image file: " + path.u8string();
        return false;
    }
    std::vector<std::uint8_t> encoded(static_cast<std::size_t>(size));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(encoded.data()), size))
    {
        error = "Failed reading image bytes: " + path.u8string();
        return false;
    }
    int w = 0, h = 0, ch = 0;
    stbi_uc* pixels = stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()), &w, &h, &ch, 4);
    if (!pixels || w <= 0 || h <= 0)
    {
        if (pixels)
            stbi_image_free(pixels);
        error = "stb_image failed decoding: " + path.u8string();
        return false;
    }
    outImage.width = w;
    outImage.height = h;
    outImage.rgba.assign(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
    stbi_image_free(pixels);
    return true;
}

bool LoadSourceAsset(const fs::path& path, const IngestOptions& options,
    SourceAsset& outAsset, std::vector<std::string>& warnings, std::string& error)
{
    error.clear();
    outAsset = {};
    std::error_code ec;
    if (!fs::exists(path, ec))
    {
        error = "Source path does not exist: " + path.u8string();
        return false;
    }

    fs::path modelFile;
    fs::path assetDir;
    std::string baseName;

    if (fs::is_regular_file(path, ec))
    {
        const std::string ext = LowerExt(path);
        if (!IsModelExtension(ext))
        {
            error = "Unsupported source file extension (expected .glb, .gltf, or .fbx): " + path.u8string();
            return false;
        }
        modelFile = path;
        assetDir = path.parent_path();
        baseName = path.stem().u8string();
    }
    else if (fs::is_directory(path, ec))
    {
        assetDir = path;
        baseName = path.filename().u8string();
        std::vector<fs::path> models;
        for (const auto& entry : fs::directory_iterator(path, ec))
        {
            if (entry.is_regular_file(ec) && IsModelExtension(LowerExt(entry.path())))
                models.push_back(entry.path());
        }
        std::sort(models.begin(), models.end());
        if (!models.empty())
            modelFile = models.front();
    }
    else
    {
        error = "Unsupported source path type: " + path.u8string();
        return false;
    }

    outAsset.id = SanitizeAssetId(baseName);
    outAsset.displayName = baseName;
    std::vector<fs::path> trackedFiles;

    if (!modelFile.empty())
    {
        const std::string ext = LowerExt(modelFile);
        const bool ok = (ext == ".fbx")
            ? LoadFbxSource(modelFile, outAsset, trackedFiles, warnings, error)
            : LoadGltfSource(modelFile, outAsset, trackedFiles, warnings, error);
        if (!ok)
            return false;
        outAsset.category = InferCategoryFromName(outAsset.id);
    }
    else
    {
        // Pure scanned surface_material directory (textures only, no 3D mesh).
        const auto candidates = CollectCandidateTextureFiles(assetDir);
        SourceMaterial surfMat;
        surfMat.slot = "surface";
        surfMat.metallicFactor = 0.0f;
        surfMat.roughnessFactor = 1.0f;
        ApplyDirectoryTexturesToMaterial(candidates, surfMat, trackedFiles, warnings);
        if (!surfMat.albedo.IsValid() && !surfMat.normal.IsValid())
        {
            error = "Directory contains neither a .glb/.gltf/.fbx model nor recognizable PBR textures: " + path.u8string();
            return false;
        }
        outAsset.isSurfaceMaterial = true;
        outAsset.sourceKind = "surface_material";
        outAsset.category = "surface_material";
        outAsset.subcategory = "terrain";
        outAsset.materials.push_back(std::move(surfMat));
    }

    LoadSidecarMetadata(assetDir, modelFile.empty() ? std::string{} : modelFile.stem().u8string(),
        outAsset, trackedFiles, warnings);

    // Apply CLI overrides on top of sidecar metadata.
    if (!options.idOverride.empty())
        outAsset.id = SanitizeAssetId(options.idOverride);
    if (!options.displayNameOverride.empty())
        outAsset.displayName = options.displayNameOverride;
    if (!options.categoryOverride.empty())
        outAsset.category = ToLower(options.categoryOverride);
    if (!options.subcategoryOverride.empty())
        outAsset.subcategory = ToLower(options.subcategoryOverride);
    for (const auto& b : options.biomeTags)
        outAsset.biomeTags.push_back(ToLower(b));
    for (const auto& t : options.tags)
        outAsset.tags.push_back(ToLower(t));

    // Deduplicate tags.
    auto dedup = [](std::vector<std::string>& vec) {
        std::sort(vec.begin(), vec.end());
        vec.erase(std::unique(vec.begin(), vec.end()), vec.end());
    };
    dedup(outAsset.biomeTags);
    dedup(outAsset.tags);

    // Apply sidecar double_sided / shading_model overrides to materials.
    for (auto& m : outAsset.materials)
    {
        if (outAsset.hasCustomDoubleSided)
            m.doubleSided = outAsset.customDoubleSided;
        if (outAsset.customShadingModel)
            m.shadingModel = *outAsset.customShadingModel;
        else if (outAsset.category == "foliage" || outAsset.category == "shrub" || m.alphaMode == "mask")
        {
            if (m.shadingModel == "standard_pbr" && (outAsset.category == "foliage" || outAsset.category == "shrub"))
                m.shadingModel = "foliage_sss";
        }
    }

    outAsset.sourceHash = ComputeFilesSha256(trackedFiles);
    return true;
}

std::vector<fs::path> DiscoverSourceAssets(const fs::path& rootPath)
{
    std::vector<fs::path> results;
    std::error_code ec;
    if (!fs::exists(rootPath, ec))
        return results;
    if (fs::is_regular_file(rootPath, ec))
    {
        if (IsModelExtension(LowerExt(rootPath)))
            results.push_back(rootPath);
        return results;
    }

    auto hasDirectModel = [&](const fs::path& dir) -> std::vector<fs::path> {
        std::vector<fs::path> m;
        for (const auto& e : fs::directory_iterator(dir, ec))
        {
            if (e.is_regular_file(ec) && IsModelExtension(LowerExt(e.path())))
                m.push_back(e.path());
        }
        std::sort(m.begin(), m.end());
        return m;
    };

    auto hasRecognizedTextures = [&](const fs::path& dir) -> bool {
        const auto cands = CollectCandidateTextureFiles(dir);
        for (const auto& f : cands)
        {
            const auto ch = ClassifyTextureFilename(f);
            if (ch == TextureChannelMatch::Albedo || ch == TextureChannelMatch::NormalGl ||
                ch == TextureChannelMatch::NormalDx)
                return true;
        }
        return false;
    };

    const auto rootModels = hasDirectModel(rootPath);
    if (rootModels.size() == 1)
    {
        results.push_back(rootPath);
        return results;
    }
    if (rootModels.size() > 1)
    {
        return rootModels;
    }

    // Check immediate subdirectories as individual asset folders; if none, check rootPath itself as a surface_material.
    std::vector<fs::path> subDirs;
    for (const auto& e : fs::directory_iterator(rootPath, ec))
    {
        if (!e.is_directory(ec))
            continue;
        const std::string nameLower = ToLower(e.path().filename().u8string());
        if (nameLower == "textures")
            continue;
        subDirs.push_back(e.path());
    }
    std::sort(subDirs.begin(), subDirs.end());
    for (const auto& sub : subDirs)
    {
        const auto subModels = hasDirectModel(sub);
        if (subModels.size() == 1)
            results.push_back(sub);
        else if (subModels.size() > 1)
            results.insert(results.end(), subModels.begin(), subModels.end());
        else if (hasRecognizedTextures(sub))
            results.push_back(sub);
    }

    if (results.empty() && hasRecognizedTextures(rootPath))
        results.push_back(rootPath);

    return results;
}

} // namespace Aurora::Ingest
