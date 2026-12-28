#include "Core/stdheader.h"
#include "Resource/GltfStaticScene.h"
#include "Math/Matrix.h"
#include "Math/Quaternion.h"
#include "Math/Vector.h"
#include "Scene/TangentSpace.h"

#define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include "tiny_gltf.h"
#include "stb/stb_image.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>

namespace Aurora
{
namespace
{

// Right-handed Y-up (glTF) -> Right-handed Z-up (Aurora: +X right, -Y forward, +Z up), det = +1.
Vector3f GltfToAuroraVec3(const Vector3f& v)
{
    return {v.x, -v.z, v.y};
}

Vector4f GltfToAuroraTangent(const Vector4f& t)
{
    return {t.x, -t.z, t.y, t.w};
}

Matrix4f GltfToAuroraMatrix(const Matrix4f& m)
{
    static const Matrix4f C(
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, -1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
    static const Matrix4f CT(
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, -1.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
    Matrix4f tmp, out;
    MatrixMultiply(tmp, CT, m);
    MatrixMultiply(out, tmp, C);
    return out;
}

Matrix4f NodeLocalMatrixGltf(const tinygltf::Node& node)
{
    if (node.matrix.size() == 16)
    {
        // glTF stores column-major matrix for column vectors; transpose into Aurora row-vector layout.
        Matrix4f m;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                m.m[r * 4 + c] = static_cast<float>(node.matrix[r * 4 + c]);
        return m;
    }

    Vector3f s(1.0f, 1.0f, 1.0f);
    if (node.scale.size() == 3)
        s = {static_cast<float>(node.scale[0]), static_cast<float>(node.scale[1]), static_cast<float>(node.scale[2])};

    Quaternionf q = Quaternionf::IDENTITY;
    if (node.rotation.size() == 4)
    {
        q = Quaternionf(static_cast<float>(node.rotation[3]), static_cast<float>(node.rotation[0]),
            static_cast<float>(node.rotation[1]), static_cast<float>(node.rotation[2]));
        const float len = q.Length();
        q = (len > 0.0f && std::isfinite(len)) ? (q / len) : Quaternionf::IDENTITY;
    }

    Vector3f t(0.0f, 0.0f, 0.0f);
    if (node.translation.size() == 3)
        t = {static_cast<float>(node.translation[0]), static_cast<float>(node.translation[1]),
            static_cast<float>(node.translation[2])};

    Matrix4f ms(
        s.x, 0.0f, 0.0f, 0.0f,
        0.0f, s.y, 0.0f, 0.0f,
        0.0f, 0.0f, s.z, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
    // Row-vector rotation matrix from unit quaternion (w, x, y, z): v' = v * mr.
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    Matrix4f mr(
        1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz),        2.0f * (xz - wy),        0.0f,
        2.0f * (xy - wz),        1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx),        0.0f,
        2.0f * (xz + wy),        2.0f * (yz - wx),        1.0f - 2.0f * (xx + yy), 0.0f,
        0.0f,                    0.0f,                    0.0f,                    1.0f);
    Matrix4f mt, tmp, out;
    MatrixTranslation(mt, t.x, t.y, t.z);
    MatrixMultiply(tmp, ms, mr);
    MatrixMultiply(out, tmp, mt);
    return out;
}

bool DecodeGltfImage(tinygltf::Image* image, const int /*image_idx*/, std::string* err,
    std::string* /*warn*/, int req_width, int req_height, const unsigned char* bytes, int size, void* /*user_data*/)
{
    if (!image || !bytes || size <= 0)
    {
        if (err)
            *err = "Empty image bytes in glTF.";
        return false;
    }
    int w = 0, h = 0, comp = 0;
    stbi_uc* pixels = stbi_load_from_memory(bytes, size, &w, &h, &comp, 4);
    if (!pixels || w <= 0 || h <= 0)
    {
        if (pixels)
            stbi_image_free(pixels);
        if (err)
            *err = "stb_image failed to decode embedded glTF image.";
        return false;
    }
    if ((req_width > 0 && w != req_width) || (req_height > 0 && h != req_height))
    {
        stbi_image_free(pixels);
        if (err)
            *err = "Decoded image dimensions do not match glTF request.";
        return false;
    }
    image->width = w;
    image->height = h;
    image->component = 4;
    image->bits = 8;
    image->pixel_type = TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE;
    image->image.assign(pixels, pixels + static_cast<std::size_t>(w) * h * 4);
    stbi_image_free(pixels);
    return true;
}

const uint8_t* AccessorPtr(const tinygltf::Model& model, const tinygltf::Accessor& acc,
    std::size_t& outStride, std::size_t defaultStride)
{
    if (acc.bufferView < 0 || static_cast<std::size_t>(acc.bufferView) >= model.bufferViews.size())
        return nullptr;
    const auto& bv = model.bufferViews[acc.bufferView];
    if (bv.buffer < 0 || static_cast<std::size_t>(bv.buffer) >= model.buffers.size())
        return nullptr;
    const auto& buf = model.buffers[bv.buffer];
    outStride = bv.byteStride ? bv.byteStride : defaultStride;
    const std::size_t offset = bv.byteOffset + acc.byteOffset;
    if (offset >= buf.data.size())
        return nullptr;
    return buf.data.data() + offset;
}

bool ReadFloatVec(const tinygltf::Model& model, const tinygltf::Accessor& acc, int expectedType,
    int components, std::vector<float>& out, std::string& error)
{
    if (acc.sparse.isSparse || acc.type != expectedType)
    {
        error = "Unsupported sparse or mismatched accessor type.";
        return false;
    }
    if (acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT)
    {
        error = "Expected float vertex attribute accessor.";
        return false;
    }
    std::size_t stride = 0;
    const std::size_t elemBytes = static_cast<std::size_t>(components) * sizeof(float);
    const uint8_t* base = AccessorPtr(model, acc, stride, elemBytes);
    if (!base)
    {
        error = "Invalid accessor buffer view.";
        return false;
    }
    out.resize(acc.count * static_cast<std::size_t>(components));
    for (std::size_t i = 0; i < acc.count; ++i)
        std::memcpy(out.data() + i * static_cast<std::size_t>(components), base + i * stride, elemBytes);
    return true;
}

bool ReadIndices(const tinygltf::Model& model, int accessorIndex, std::vector<std::uint32_t>& out,
    std::string& error)
{
    if (accessorIndex < 0 || static_cast<std::size_t>(accessorIndex) >= model.accessors.size())
    {
        error = "Invalid index accessor.";
        return false;
    }
    const auto& acc = model.accessors[accessorIndex];
    if (acc.sparse.isSparse || acc.type != TINYGLTF_TYPE_SCALAR)
    {
        error = "Unsupported sparse or non-scalar indices.";
        return false;
    }
    const int compSize = tinygltf::GetComponentSizeInBytes(static_cast<std::uint32_t>(acc.componentType));
    if (compSize != 1 && compSize != 2 && compSize != 4)
    {
        error = "Unsupported index component type.";
        return false;
    }
    std::size_t stride = 0;
    const uint8_t* base = AccessorPtr(model, acc, stride, static_cast<std::size_t>(compSize));
    if (!base)
    {
        error = "Invalid index buffer view.";
        return false;
    }
    out.resize(acc.count);
    for (std::size_t i = 0; i < acc.count; ++i)
    {
        const uint8_t* p = base + i * stride;
        if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE)
            out[i] = *p;
        else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT)
        {
            uint16_t v = 0;
            std::memcpy(&v, p, sizeof(v));
            out[i] = v;
        }
        else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT)
        {
            uint32_t v = 0;
            std::memcpy(&v, p, sizeof(v));
            out[i] = v;
        }
        else
        {
            error = "Unsupported index component type.";
            return false;
        }
    }
    return true;
}

int ResolveTextureImage(const tinygltf::Model& model, int textureIndex)
{
    if (textureIndex < 0 || static_cast<std::size_t>(textureIndex) >= model.textures.size())
        return -1;
    const int source = model.textures[textureIndex].source;
    if (source < 0 || static_cast<std::size_t>(source) >= model.images.size())
        return -1;
    return source;
}

Vector3f TransformNormal(const Vector3f& n, const Matrix4f& m)
{
    // Cofactor transpose handles non-uniform scale cleanly in row-vector convention.
    const Vector3f r0(m._11, m._12, m._13);
    const Vector3f r1(m._21, m._22, m._23);
    const Vector3f r2(m._31, m._32, m._33);
    const Vector3f c0 = r1.Cross(r2);
    const Vector3f c1 = r2.Cross(r0);
    const Vector3f c2 = r0.Cross(r1);
    const float detSign = r0.Dot(c0) < 0.0f ? -1.0f : 1.0f;
    Vector3f out = (c0 * n.x + c1 * n.y + c2 * n.z) * detSign;
    const float lenSq = out.LengthSQ();
    if (lenSq > 1e-12f && std::isfinite(lenSq))
        out *= 1.0f / std::sqrt(lenSq);
    else
        out = {0.0f, 0.0f, 1.0f};
    return out;
}

Vector3f TransformDir(const Vector3f& v, const Matrix4f& m)
{
    return {
        v.x * m._11 + v.y * m._21 + v.z * m._31,
        v.x * m._12 + v.y * m._22 + v.z * m._32,
        v.x * m._13 + v.y * m._23 + v.z * m._33,
    };
}

} // namespace

static bool LoadStaticScene(const std::filesystem::path& path, GltfStaticScene& outScene, std::string& error,
    bool geometryOnly)
{
    error.clear();
    outScene = {};

    tinygltf::Model model;
    tinygltf::TinyGLTF loader;
    if (geometryOnly)
        loader.SetImageLoader([](tinygltf::Image*, int, std::string*, std::string*, int, int,
            const unsigned char*, int, void*) { return true; }, nullptr);
    else
        loader.SetImageLoader(DecodeGltfImage, nullptr);

    std::string ext = path.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    std::string warn;
    std::string loadErr;
    const std::string filepath = path.u8string();
    const bool ok = (ext == ".glb")
        ? loader.LoadBinaryFromFile(&model, &loadErr, &warn, filepath)
        : loader.LoadASCIIFromFile(&model, &loadErr, &warn, filepath);
    if (!ok)
    {
        error = loadErr.empty() ? "Failed to parse static glTF file." : loadErr;
        return false;
    }

    // Copy images.
    outScene.images.resize(model.images.size());
    for (std::size_t i = 0; i < model.images.size(); ++i)
    {
        const auto& src = model.images[i];
        auto& dst = outScene.images[i];
        dst.width = src.width;
        dst.height = src.height;
        dst.rgba = src.image;
    }

    // Copy materials.
    outScene.materials.resize(model.materials.size());
    for (std::size_t i = 0; i < model.materials.size(); ++i)
    {
        const auto& src = model.materials[i];
        auto& dst = outScene.materials[i];
        dst.name = src.name;
        const auto& pbr = src.pbrMetallicRoughness;
        if (pbr.baseColorFactor.size() == 4)
        {
            for (int c = 0; c < 4; ++c)
                dst.baseColorFactor[c] = static_cast<float>(pbr.baseColorFactor[c]);
        }
        dst.metallicFactor = static_cast<float>(pbr.metallicFactor);
        dst.roughnessFactor = static_cast<float>(pbr.roughnessFactor);
        dst.normalScale = static_cast<float>(src.normalTexture.scale);
        dst.occlusionStrength = static_cast<float>(src.occlusionTexture.strength);
        if (src.emissiveFactor.size() == 3)
        {
            for (int c = 0; c < 3; ++c)
                dst.emissiveFactor[c] = static_cast<float>(src.emissiveFactor[c]);
        }
        const auto emissive = src.extensions.find("KHR_materials_emissive_strength");
        if (emissive != src.extensions.end() && emissive->second.Has("emissiveStrength"))
        {
            const auto& strength = emissive->second.Get("emissiveStrength");
            if (strength.IsNumber())
            {
                const float scale = static_cast<float>(strength.GetNumberAsDouble());
                if (std::isfinite(scale) && scale >= 0.0f)
                    for (float& c : dst.emissiveFactor) c *= scale;
            }
        }
        dst.alphaCutoff = static_cast<float>(src.alphaCutoff);
        dst.doubleSided = src.doubleSided;
        if (src.alphaMode == "MASK")
            dst.alphaMode = GltfAlphaMode::Mask;
        else if (src.alphaMode == "BLEND")
            dst.alphaMode = GltfAlphaMode::Blend;
        else
            dst.alphaMode = GltfAlphaMode::Opaque;

        dst.baseColorImage = ResolveTextureImage(model, pbr.baseColorTexture.index);
        dst.metallicRoughnessImage = ResolveTextureImage(model, pbr.metallicRoughnessTexture.index);
        dst.normalImage = ResolveTextureImage(model, src.normalTexture.index);
        dst.occlusionImage = ResolveTextureImage(model, src.occlusionTexture.index);
        dst.emissiveImage = ResolveTextureImage(model, src.emissiveTexture.index);
    }

    auto appendNodeMesh = [&](const tinygltf::Node& node, const Matrix4f& auroraWorld) -> bool {
        if (node.mesh < 0 || static_cast<std::size_t>(node.mesh) >= model.meshes.size())
            return true;
        const auto& mesh = model.meshes[node.mesh];
        for (std::size_t primIdx = 0; primIdx < mesh.primitives.size(); ++primIdx)
        {
            const auto& prim = mesh.primitives[primIdx];
            if (prim.mode != TINYGLTF_MODE_TRIANGLES)
                continue;

            const auto posIt = prim.attributes.find("POSITION");
            if (posIt == prim.attributes.end())
                continue;

            std::vector<float> posRaw;
            if (!ReadFloatVec(model, model.accessors[posIt->second], TINYGLTF_TYPE_VEC3, 3, posRaw, error))
                return false;
            const std::size_t vertCount = posRaw.size() / 3;
            if (vertCount == 0)
                continue;

            std::vector<std::uint32_t> primIndices;
            if (prim.indices >= 0)
            {
                if (!ReadIndices(model, prim.indices, primIndices, error))
                    return false;
            }
            else
            {
                primIndices.resize(vertCount);
                for (std::size_t i = 0; i < vertCount; ++i)
                    primIndices[i] = static_cast<std::uint32_t>(i);
            }
            if (primIndices.size() < 3)
                continue;

            std::vector<float> normRaw;
            const auto normIt = prim.attributes.find("NORMAL");
            if (normIt != prim.attributes.end())
                ReadFloatVec(model, model.accessors[normIt->second], TINYGLTF_TYPE_VEC3, 3, normRaw, error);

            std::vector<float> tanRaw;
            const auto tanIt = prim.attributes.find("TANGENT");
            if (tanIt != prim.attributes.end())
                ReadFloatVec(model, model.accessors[tanIt->second], TINYGLTF_TYPE_VEC4, 4, tanRaw, error);

            std::vector<float> uvRaw;
            const auto uvIt = prim.attributes.find("TEXCOORD_0");
            if (uvIt != prim.attributes.end())
                ReadFloatVec(model, model.accessors[uvIt->second], TINYGLTF_TYPE_VEC2, 2, uvRaw, error);

            std::vector<Vector3f> positions(vertCount);
            std::vector<Vector3f> normals(vertCount, Vector3f(0.0f, 0.0f, 1.0f));
            std::vector<Vector2f> uvs(vertCount, Vector2f(0.0f, 0.0f));
            std::vector<Vector4f> tangents(vertCount, Vector4f(0.0f, 0.0f, 0.0f, 0.0f));

            const bool hasNorm = normRaw.size() == vertCount * 3;
            const bool hasUv = uvRaw.size() == vertCount * 2;
            const bool hasTan = tanRaw.size() == vertCount * 4;

            for (std::size_t v = 0; v < vertCount; ++v)
            {
                const Vector3f pAurora = GltfToAuroraVec3({posRaw[v * 3], posRaw[v * 3 + 1], posRaw[v * 3 + 2]});
                positions[v] = pAurora * auroraWorld;
                if (hasNorm)
                {
                    const Vector3f nAurora = GltfToAuroraVec3({normRaw[v * 3], normRaw[v * 3 + 1], normRaw[v * 3 + 2]});
                    normals[v] = TransformNormal(nAurora, auroraWorld);
                }
                if (hasUv)
                {
                    uvs[v] = {uvRaw[v * 2], uvRaw[v * 2 + 1]};
                }
            }

            if (!hasNorm)
            {
                std::vector<Vector3f> accum(vertCount, Vector3f::ZERO);
                for (std::size_t i = 0; i + 2 < primIndices.size(); i += 3)
                {
                    const uint32_t i0 = primIndices[i], i1 = primIndices[i + 1], i2 = primIndices[i + 2];
                    if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount)
                        continue;
                    const Vector3f faceN = (positions[i1] - positions[i0]).Cross(positions[i2] - positions[i0]);
                    accum[i0] += faceN;
                    accum[i1] += faceN;
                    accum[i2] += faceN;
                }
                for (std::size_t v = 0; v < vertCount; ++v)
                {
                    const float lenSq = accum[v].LengthSQ();
                    normals[v] = (lenSq > 1e-12f) ? (accum[v] * (1.0f / std::sqrt(lenSq))) : Vector3f(0.0f, 0.0f, 1.0f);
                }
            }

            const long triCount = static_cast<long>(primIndices.size() / 3);
            if (hasTan)
            {
                const float det = auroraWorld._11 * (auroraWorld._22 * auroraWorld._33 - auroraWorld._23 * auroraWorld._32)
                    - auroraWorld._12 * (auroraWorld._21 * auroraWorld._33 - auroraWorld._23 * auroraWorld._31)
                    + auroraWorld._13 * (auroraWorld._21 * auroraWorld._32 - auroraWorld._22 * auroraWorld._31);
                const float detSign = det < 0.0f ? -1.0f : 1.0f;
                for (std::size_t v = 0; v < vertCount; ++v)
                {
                    const Vector4f tAurora = GltfToAuroraTangent(
                        {tanRaw[v * 4], tanRaw[v * 4 + 1], tanRaw[v * 4 + 2], tanRaw[v * 4 + 3]});
                    Vector3f tWorld = TransformDir({tAurora.x, tAurora.y, tAurora.z}, auroraWorld);
                    tWorld -= normals[v] * normals[v].Dot(tWorld);
                    const float lenSq = tWorld.LengthSQ();
                    if (lenSq > 1e-10f && std::isfinite(lenSq))
                    {
                        tWorld *= 1.0f / std::sqrt(lenSq);
                        tangents[v] = {tWorld.x, tWorld.y, tWorld.z, (tAurora.w < 0.0f ? -1.0f : 1.0f) * detSign};
                    }
                }
            }
            else if (hasUv && triCount > 0)
            {
                CalculateTangentArray(static_cast<long>(vertCount), positions.data(), normals.data(),
                    uvs.data(), triCount, primIndices.data(), tangents.data());
            }

            // Flip winding if transform has negative determinant.
            const float det = auroraWorld._11 * (auroraWorld._22 * auroraWorld._33 - auroraWorld._23 * auroraWorld._32)
                - auroraWorld._12 * (auroraWorld._21 * auroraWorld._33 - auroraWorld._23 * auroraWorld._31)
                + auroraWorld._13 * (auroraWorld._21 * auroraWorld._32 - auroraWorld._22 * auroraWorld._31);

            const std::uint32_t baseVertex = static_cast<std::uint32_t>(outScene.vertices.size());
            const std::uint32_t firstIndex = static_cast<std::uint32_t>(outScene.indices.size());
            AABB subBounds;

            outScene.vertices.reserve(outScene.vertices.size() + vertCount);
            for (std::size_t v = 0; v < vertCount; ++v)
            {
                GltfStaticVertex outV;
                outV.position = {positions[v].x, positions[v].y, positions[v].z};
                outV.normal = {normals[v].x, normals[v].y, normals[v].z};
                outV.tangent = {tangents[v].x, tangents[v].y, tangents[v].z, tangents[v].w};
                outV.uv0 = {uvs[v].x, uvs[v].y};
                outScene.vertices.push_back(outV);
                subBounds.Merge(positions[v]);
                outScene.bounds.Merge(positions[v]);
            }

            const std::size_t validIndexCount = static_cast<std::size_t>(triCount) * 3;
            outScene.indices.reserve(outScene.indices.size() + validIndexCount);
            for (std::size_t i = 0; i < validIndexCount; i += 3)
            {
                const std::uint32_t i0 = primIndices[i];
                const std::uint32_t i1 = primIndices[i + 1];
                const std::uint32_t i2 = primIndices[i + 2];
                if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount)
                    continue;
                outScene.indices.push_back(baseVertex + i0);
                if (det < 0.0f)
                {
                    outScene.indices.push_back(baseVertex + i2);
                    outScene.indices.push_back(baseVertex + i1);
                }
                else
                {
                    outScene.indices.push_back(baseVertex + i1);
                    outScene.indices.push_back(baseVertex + i2);
                }
            }

            GltfStaticSubMesh sub;
            sub.name = mesh.name;
            if (mesh.primitives.size() > 1)
                sub.name += "_p" + std::to_string(primIdx);
            sub.nodeName = node.name;
            sub.firstIndex = firstIndex;
            sub.indexCount = static_cast<std::uint32_t>(outScene.indices.size()) - firstIndex;
            sub.materialIndex = prim.material;
            sub.bounds = subBounds;
            if (sub.indexCount > 0)
                outScene.subMeshes.push_back(std::move(sub));
        }
        return true;
    };

    std::function<bool(int, const Matrix4f&)> walkNode = [&](int nodeIndex, const Matrix4f& parentGltf) -> bool {
        if (nodeIndex < 0 || static_cast<std::size_t>(nodeIndex) >= model.nodes.size())
            return true;
        const auto& node = model.nodes[nodeIndex];
        Matrix4f worldGltf;
        MatrixMultiply(worldGltf, NodeLocalMatrixGltf(node), parentGltf);
        const Matrix4f worldAurora = GltfToAuroraMatrix(worldGltf);
        if (!appendNodeMesh(node, worldAurora))
            return false;
        for (int child : node.children)
        {
            if (!walkNode(child, worldGltf))
                return false;
        }
        return true;
    };

    if (!model.scenes.empty())
    {
        const int sceneIdx = (model.defaultScene >= 0 &&
            static_cast<std::size_t>(model.defaultScene) < model.scenes.size())
            ? model.defaultScene
            : 0;
        for (int rootNode : model.scenes[sceneIdx].nodes)
        {
            if (!walkNode(rootNode, Matrix4f::IDENTITY))
                return false;
        }
    }
    else
    {
        for (std::size_t i = 0; i < model.nodes.size(); ++i)
        {
            if (!walkNode(static_cast<int>(i), Matrix4f::IDENTITY))
                return false;
        }
    }

    if (outScene.subMeshes.empty() || outScene.vertices.empty() || outScene.indices.empty())
    {
        error = "Static glTF scene contains no triangle geometry.";
        return false;
    }

    return true;
}

bool LoadGltfStaticScene(const std::filesystem::path& path, GltfStaticScene& outScene, std::string& error)
{
    return LoadStaticScene(path, outScene, error, false);
}

bool LoadGltfStaticGeometry(const std::filesystem::path& path, GltfStaticScene& outScene, std::string& error)
{
    return LoadStaticScene(path, outScene, error, true);
}

} // namespace Aurora
