#include "Render/MeshGen/GlbExporter.h"
#include "tinygltf/json.hpp"
#include "zip/zlib.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>

namespace Aurora::MeshGen
{
namespace
{

using nlohmann::json;
namespace fs = std::filesystem;

void AppendU32LE(std::vector<std::uint8_t>& buf, std::uint32_t v)
{
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

void AppendU32BE(std::vector<std::uint8_t>& buf, std::uint32_t v)
{
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void WritePngChunk(std::vector<std::uint8_t>& out, const char type[4],
    const std::uint8_t* data, std::size_t size)
{
    AppendU32BE(out, static_cast<std::uint32_t>(size));
    const std::size_t crcStart = out.size();
    out.insert(out.end(), type, type + 4);
    if (size > 0 && data)
        out.insert(out.end(), data, data + size);
    const uLong crc = ::crc32(0L, out.data() + crcStart, static_cast<uInt>(out.size() - crcStart));
    AppendU32BE(out, static_cast<std::uint32_t>(crc));
}

void Pad4(std::vector<std::uint8_t>& buf, std::uint8_t fill)
{
    while ((buf.size() & 3u) != 0u)
        buf.push_back(fill);
}

std::size_t AppendBytesAligned(std::vector<std::uint8_t>& bin, const void* data, std::size_t size)
{
    Pad4(bin, 0);
    const std::size_t offset = bin.size();
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    bin.insert(bin.end(), bytes, bytes + size);
    Pad4(bin, 0);
    return offset;
}

float SrgbToLinear(float c)
{
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.04045f ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

} // namespace

bool EncodeRgba8Png(int width, int height, const std::uint8_t* rgba,
    std::vector<std::uint8_t>& outPng, std::string& error)
{
    outPng.clear();
    if (width <= 0 || height <= 0 || !rgba)
    {
        error = "EncodeRgba8Png: invalid dimensions or null buffer.";
        return false;
    }
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4u;
    std::vector<std::uint8_t> raw;
    raw.reserve((rowBytes + 1u) * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y)
    {
        raw.push_back(0); // PNG filter type: None
        const std::uint8_t* row = rgba + static_cast<std::size_t>(y) * rowBytes;
        raw.insert(raw.end(), row, row + rowBytes);
    }

    uLongf compSize = ::compressBound(static_cast<uLong>(raw.size()));
    std::vector<std::uint8_t> compressed(compSize);
    const int zRet = ::compress2(compressed.data(), &compSize, raw.data(),
        static_cast<uLong>(raw.size()), Z_BEST_SPEED);
    if (zRet != Z_OK)
    {
        error = "EncodeRgba8Png: zlib compress2 failed.";
        return false;
    }
    compressed.resize(compSize);

    static constexpr std::uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    outPng.insert(outPng.end(), kSig, kSig + 8);

    std::vector<std::uint8_t> ihdr;
    ihdr.reserve(13);
    AppendU32BE(ihdr, static_cast<std::uint32_t>(width));
    AppendU32BE(ihdr, static_cast<std::uint32_t>(height));
    ihdr.push_back(8); // bit depth
    ihdr.push_back(6); // RGBA
    ihdr.push_back(0); // deflate
    ihdr.push_back(0); // filter
    ihdr.push_back(0); // non-interlaced
    WritePngChunk(outPng, "IHDR", ihdr.data(), ihdr.size());
    WritePngChunk(outPng, "IDAT", compressed.data(), compressed.size());
    WritePngChunk(outPng, "IEND", nullptr, 0);
    return true;
}

bool ExportProceduralGlb(const fs::path& outputPath,
    const ProceduralModelData& model,
    const ProceduralMaterialSet* materials,
    const std::unordered_map<std::string, BakedMaterialImages>* bakedImages,
    std::string& error)
{
    if (model.vertices.empty() || model.indices.empty() || model.subMeshes.empty())
    {
        error = "ExportProceduralGlb: model has no geometry.";
        return false;
    }

    const std::size_t vCount = model.vertices.size();
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> tangents;
    std::vector<float> uvs;
    positions.reserve(vCount * 3);
    normals.reserve(vCount * 3);
    tangents.reserve(vCount * 4);
    uvs.reserve(vCount * 2);

    std::array<float, 3> pMin{1e30f, 1e30f, 1e30f};
    std::array<float, 3> pMax{-1e30f, -1e30f, -1e30f};

    // Exact inverse of GltfStaticScene: Aurora (x, y, z) -> glTF (x, z, -y), uv (u, 1-v).
    for (const auto& v : model.vertices)
    {
        const float px = v.position[0];
        const float py = v.position[2];
        const float pz = -v.position[1];
        positions.push_back(px);
        positions.push_back(py);
        positions.push_back(pz);
        pMin[0] = (std::min)(pMin[0], px);
        pMin[1] = (std::min)(pMin[1], py);
        pMin[2] = (std::min)(pMin[2], pz);
        pMax[0] = (std::max)(pMax[0], px);
        pMax[1] = (std::max)(pMax[1], py);
        pMax[2] = (std::max)(pMax[2], pz);

        normals.push_back(v.normal[0]);
        normals.push_back(v.normal[2]);
        normals.push_back(-v.normal[1]);

        tangents.push_back(v.tangent[0]);
        tangents.push_back(v.tangent[2]);
        tangents.push_back(-v.tangent[1]);
        tangents.push_back(v.tangent[3]);

        uvs.push_back(v.uv0[0]);
        uvs.push_back(1.0f - v.uv0[1]);
    }

    std::vector<std::uint8_t> bin;
    json bufferViews = json::array();
    json accessors = json::array();
    json imagesJson = json::array();
    json texturesJson = json::array();
    json materialsJson = json::array();

    auto addBufferView = [&](const void* data, std::size_t byteLen, int target) -> int {
        const std::size_t offset = AppendBytesAligned(bin, data, byteLen);
        const int idx = static_cast<int>(bufferViews.size());
        json bv{{"buffer", 0}, {"byteOffset", offset}, {"byteLength", byteLen}};
        if (target != 0)
            bv["target"] = target;
        bufferViews.push_back(std::move(bv));
        return idx;
    };

    auto embedPngTexture = [&](const BakedTextureImage& img, const std::string& name) -> int {
        std::vector<std::uint8_t> png;
        if (!EncodeRgba8Png(img.width, img.height, img.rgba.data(), png, error))
            return -1;
        const int bv = addBufferView(png.data(), png.size(), 0);
        const int imgIdx = static_cast<int>(imagesJson.size());
        imagesJson.push_back(json{{"name", name}, {"mimeType", "image/png"}, {"bufferView", bv}});
        const int texIdx = static_cast<int>(texturesJson.size());
        texturesJson.push_back(json{{"sampler", 0}, {"source", imgIdx}});
        return texIdx;
    };

    std::map<std::string, int> matMap;
    json primitives = json::array();
    for (const auto& sm : model.subMeshes)
    {
        if (sm.indexCount == 0)
            continue;
        int matIdx = -1;
        if (const auto it = matMap.find(sm.materialSlot); it != matMap.end())
        {
            matIdx = it->second;
        }
        else
        {
            matIdx = static_cast<int>(materialsJson.size());
            json pbr{
                {"baseColorFactor", {0.8f, 0.8f, 0.8f, 1.0f}},
                {"metallicFactor", 0.0f},
                {"roughnessFactor", 0.5f},
            };
            json matJson{{"name", sm.materialSlot}, {"pbrMetallicRoughness", pbr}};

            if (materials)
            {
                if (const auto* desc = materials->Find(sm.materialSlot))
                {
                    matJson["pbrMetallicRoughness"]["baseColorFactor"] = {
                        SrgbToLinear(desc->baseColor.x),
                        SrgbToLinear(desc->baseColor.y),
                        SrgbToLinear(desc->baseColor.z),
                        std::clamp(desc->baseColor.w, 0.0f, 1.0f),
                    };
                    matJson["pbrMetallicRoughness"]["metallicFactor"] = desc->metallic;
                    matJson["pbrMetallicRoughness"]["roughnessFactor"] = desc->roughness;
                    if (desc->emissive.LengthSQ() > 1e-6f)
                    {
                        matJson["emissiveFactor"] = {
                            (std::min)(1.0f, SrgbToLinear(desc->emissive.x)),
                            (std::min)(1.0f, SrgbToLinear(desc->emissive.y)),
                            (std::min)(1.0f, SrgbToLinear(desc->emissive.z)),
                        };
                    }
                    if (desc->alphaCutoff > 0.0f)
                    {
                        matJson["alphaMode"] = "MASK";
                        matJson["alphaCutoff"] = desc->alphaCutoff;
                    }
                }
            }

            if (bakedImages)
            {
                if (const auto bi = bakedImages->find(sm.materialSlot); bi != bakedImages->end())
                {
                    const auto& imgs = bi->second;
                    if (imgs.baseColorSrgb)
                    {
                        const int t = embedPngTexture(*imgs.baseColorSrgb, sm.materialSlot + "_baseColor");
                        if (t < 0) return false;
                        matJson["pbrMetallicRoughness"]["baseColorTexture"] = json{{"index", t}};
                        matJson["pbrMetallicRoughness"]["baseColorFactor"] = {1.0f, 1.0f, 1.0f, 1.0f};
                    }
                    if (imgs.metallicRoughness)
                    {
                        const int t = embedPngTexture(*imgs.metallicRoughness, sm.materialSlot + "_mr");
                        if (t < 0) return false;
                        matJson["pbrMetallicRoughness"]["metallicRoughnessTexture"] = json{{"index", t}};
                        matJson["pbrMetallicRoughness"]["metallicFactor"] = 1.0f;
                        matJson["pbrMetallicRoughness"]["roughnessFactor"] = 1.0f;
                    }
                    if (imgs.normalUnorm)
                    {
                        const int t = embedPngTexture(*imgs.normalUnorm, sm.materialSlot + "_normal");
                        if (t < 0) return false;
                        matJson["normalTexture"] = json{{"index", t}};
                    }
                    if (imgs.occlusion)
                    {
                        const int t = embedPngTexture(*imgs.occlusion, sm.materialSlot + "_ao");
                        if (t < 0) return false;
                        matJson["occlusionTexture"] = json{{"index", t}};
                    }
                    if (imgs.emissiveSrgb)
                    {
                        const int t = embedPngTexture(*imgs.emissiveSrgb, sm.materialSlot + "_emissive");
                        if (t < 0) return false;
                        matJson["emissiveTexture"] = json{{"index", t}};
                        matJson["emissiveFactor"] = {1.0f, 1.0f, 1.0f};
                    }
                }
            }

            materialsJson.push_back(std::move(matJson));
            matMap.emplace(sm.materialSlot, matIdx);
        }

        // Emit compact per-primitive vertex attributes so loaders never duplicate unrelated vertices.
        std::unordered_map<std::uint32_t, std::uint32_t> remap;
        std::vector<float> subPos, subNrm, subTan, subUv;
        std::vector<std::uint32_t> subIdx;
        subIdx.reserve(sm.indexCount);
        std::array<float, 3> spMin{1e30f, 1e30f, 1e30f};
        std::array<float, 3> spMax{-1e30f, -1e30f, -1e30f};

        for (std::uint32_t i = 0; i < sm.indexCount; ++i)
        {
            const std::uint32_t origIdx = model.indices[sm.firstIndex + i];
            auto it = remap.find(origIdx);
            if (it == remap.end())
            {
                const std::uint32_t local = static_cast<std::uint32_t>(subPos.size() / 3);
                it = remap.emplace(origIdx, local).first;
                const float px = positions[origIdx * 3 + 0];
                const float py = positions[origIdx * 3 + 1];
                const float pz = positions[origIdx * 3 + 2];
                subPos.push_back(px); subPos.push_back(py); subPos.push_back(pz);
                spMin[0] = (std::min)(spMin[0], px); spMin[1] = (std::min)(spMin[1], py); spMin[2] = (std::min)(spMin[2], pz);
                spMax[0] = (std::max)(spMax[0], px); spMax[1] = (std::max)(spMax[1], py); spMax[2] = (std::max)(spMax[2], pz);
                subNrm.push_back(normals[origIdx * 3 + 0]);
                subNrm.push_back(normals[origIdx * 3 + 1]);
                subNrm.push_back(normals[origIdx * 3 + 2]);
                subTan.push_back(tangents[origIdx * 4 + 0]);
                subTan.push_back(tangents[origIdx * 4 + 1]);
                subTan.push_back(tangents[origIdx * 4 + 2]);
                subTan.push_back(tangents[origIdx * 4 + 3]);
                subUv.push_back(uvs[origIdx * 2 + 0]);
                subUv.push_back(uvs[origIdx * 2 + 1]);
            }
            subIdx.push_back(it->second);
        }

        const std::size_t subVCount = subPos.size() / 3;
        const int bvSubPos = addBufferView(subPos.data(), subPos.size() * sizeof(float), 34962);
        const int bvSubNrm = addBufferView(subNrm.data(), subNrm.size() * sizeof(float), 34962);
        const int bvSubTan = addBufferView(subTan.data(), subTan.size() * sizeof(float), 34962);
        const int bvSubUv  = addBufferView(subUv.data(), subUv.size() * sizeof(float), 34962);
        const int bvSubIdx = addBufferView(subIdx.data(), subIdx.size() * sizeof(std::uint32_t), 34963);

        const int accPos = static_cast<int>(accessors.size());
        accessors.push_back(json{
            {"bufferView", bvSubPos}, {"componentType", 5126}, {"count", subVCount}, {"type", "VEC3"},
            {"min", {spMin[0], spMin[1], spMin[2]}}, {"max", {spMax[0], spMax[1], spMax[2]}},
        });
        const int accNrm = static_cast<int>(accessors.size());
        accessors.push_back(json{{"bufferView", bvSubNrm}, {"componentType", 5126}, {"count", subVCount}, {"type", "VEC3"}});
        const int accTan = static_cast<int>(accessors.size());
        accessors.push_back(json{{"bufferView", bvSubTan}, {"componentType", 5126}, {"count", subVCount}, {"type", "VEC4"}});
        const int accUv = static_cast<int>(accessors.size());
        accessors.push_back(json{{"bufferView", bvSubUv}, {"componentType", 5126}, {"count", subVCount}, {"type", "VEC2"}});
        const int accIdx = static_cast<int>(accessors.size());
        accessors.push_back(json{{"bufferView", bvSubIdx}, {"componentType", 5125}, {"count", subIdx.size()}, {"type", "SCALAR"}});

        primitives.push_back(json{
            {"attributes", json{
                {"POSITION", accPos},
                {"NORMAL", accNrm},
                {"TANGENT", accTan},
                {"TEXCOORD_0", accUv},
            }},
            {"indices", accIdx},
            {"material", matIdx},
            {"mode", 4},
        });
    }

    json gltf{
        {"asset", json{{"version", "2.0"}, {"generator", "AuroraEngine MeshGen"}}},
        {"scene", 0},
        {"scenes", json::array({json{{"nodes", json::array({0})}}})},
        {"nodes", json::array({json{{"mesh", 0}, {"name", "ProceduralMesh"}}})},
        {"meshes", json::array({json{{"name", "ProceduralMesh"}, {"primitives", std::move(primitives)}}})},
        {"materials", std::move(materialsJson)},
        {"buffers", json::array({json{{"byteLength", bin.size()}}})},
        {"bufferViews", std::move(bufferViews)},
        {"accessors", std::move(accessors)},
    };
    if (!texturesJson.empty())
    {
        gltf["samplers"] = json::array({json{
            {"magFilter", 9729}, {"minFilter", 9987}, {"wrapS", 10497}, {"wrapT", 10497},
        }});
        gltf["images"] = std::move(imagesJson);
        gltf["textures"] = std::move(texturesJson);
    }

    std::string jsonText = gltf.dump();
    while ((jsonText.size() & 3u) != 0u)
        jsonText.push_back(' ');

    const std::uint32_t totalLen = static_cast<std::uint32_t>(12u + 8u + jsonText.size() + 8u + bin.size());
    std::vector<std::uint8_t> glb;
    glb.reserve(totalLen);
    AppendU32LE(glb, 0x46546C67u); // "glTF"
    AppendU32LE(glb, 2u);           // version 2
    AppendU32LE(glb, totalLen);
    AppendU32LE(glb, static_cast<std::uint32_t>(jsonText.size()));
    AppendU32LE(glb, 0x4E4F534Au); // "JSON"
    glb.insert(glb.end(), jsonText.begin(), jsonText.end());
    AppendU32LE(glb, static_cast<std::uint32_t>(bin.size()));
    AppendU32LE(glb, 0x004E4942u); // "BIN\0"
    glb.insert(glb.end(), bin.begin(), bin.end());

    std::error_code ec;
    if (outputPath.has_parent_path())
        fs::create_directories(outputPath.parent_path(), ec);
    const fs::path tmpPath = outputPath.u8string() + ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            error = "Cannot open GLB output file: " + outputPath.u8string();
            return false;
        }
        out.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        out.flush();
        if (!out)
        {
            error = "Failed writing GLB output file: " + outputPath.u8string();
            return false;
        }
    }
    fs::rename(tmpPath, outputPath, ec);
    if (ec)
    {
        fs::remove(outputPath, ec);
        ec.clear();
        fs::rename(tmpPath, outputPath, ec);
        if (ec)
        {
            fs::remove(tmpPath, ec);
            error = "Failed renaming temporary GLB file: " + outputPath.u8string();
            return false;
        }
    }
    return true;
}

} // namespace Aurora::MeshGen
