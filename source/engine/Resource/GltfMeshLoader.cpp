#include "Core/stdheader.h"

#include "Resource/GltfMeshLoader.h"
#include "Scene/CGeometry.h"
#include "Resource/FileSystem.h"
#include "Core/Log.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#if defined(__ANDROID__)
#include <android/asset_manager.h>
#endif

#define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#define TINYGLTF_IMPLEMENTATION
#include "tiny_gltf.h"

namespace Aurora
{

#if defined(__ANDROID__)
static ::AAssetManager* g_GltfAAssetManager = nullptr;

void SetGltfAndroidAssetManager(::AAssetManager* mgr)
{
    g_GltfAAssetManager = mgr;
}
#endif

namespace
{

static std::string NormalizeSlashes(std::string p)
{
    std::replace(p.begin(), p.end(), '\\', '/');
    return p;
}

#if defined(__ANDROID__)
static std::string StripAssetsPrefixForAndroid(const std::string& pathIn)
{
    std::string path = NormalizeSlashes(pathIn);
    const char kPrefix[] = "assets/";
    if (path.size() >= sizeof(kPrefix) - 1 &&
        std::strncmp(path.c_str(), kPrefix, sizeof(kPrefix) - 1) == 0)
    {
        return path.substr(sizeof(kPrefix) - 1);
    }
    return path;
}
#endif

static bool ReadWholeFileStd(const std::string& filepath, std::vector<unsigned char>* out, std::string* err)
{
    std::ifstream f(filepath.c_str(), std::ios::binary | std::ios::ate);
    if (!f)
    {
        if (err != nullptr)
        {
            *err += "cannot open file: " + filepath + "\n";
        }
        return false;
    }
    const std::ifstream::pos_type sz = f.tellg();
    if (sz <= 0)
    {
        if (err != nullptr)
        {
            *err += "empty or invalid file: " + filepath + "\n";
        }
        return false;
    }
    f.seekg(0, std::ios::beg);
    out->resize(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(out->data()), sz))
    {
        if (err != nullptr)
        {
            *err += "read failed: " + filepath + "\n";
        }
        return false;
    }
    return true;
}

static bool AuroraReadWholeFile(std::vector<unsigned char>* out, std::string* err, const std::string& filepath)
{
#if defined(__ANDROID__)
    if (g_GltfAAssetManager == nullptr)
    {
        if (err != nullptr)
        {
            *err += "AAssetManager not set (call nativeInitAssetManager)\n";
        }
        return false;
    }
    const std::string rel = StripAssetsPrefixForAndroid(filepath);
    AAsset* asset =
        AAssetManager_open(g_GltfAAssetManager, rel.c_str(), AASSET_MODE_STREAMING);
    if (asset == nullptr)
    {
        if (err != nullptr)
        {
            *err += "AAssetManager_open failed: " + rel + "\n";
        }
        return false;
    }
    const off_t len = AAsset_getLength(asset);
    if (len <= 0)
    {
        AAsset_close(asset);
        if (err != nullptr)
        {
            *err += "invalid asset size: " + rel + "\n";
        }
        return false;
    }
    out->resize(static_cast<size_t>(len));
    const int rd = AAsset_read(asset, out->data(), static_cast<size_t>(len));
    AAsset_close(asset);
    if (rd != len)
    {
        if (err != nullptr)
        {
            *err += "AAsset_read incomplete: " + rel + "\n";
        }
        return false;
    }
    return true;
#else
    if (GFileSys != nullptr)
    {
        FilePtr file(GFileSys->OpenFile(filepath, true));
        if (!file)
        {
            if (err != nullptr)
            {
                *err += "GFileSys->OpenFile failed: " + filepath + "\n";
            }
            return ReadWholeFileStd(filepath, out, err);
        }
        const size_t sz = file->Size();
        if (sz == 0)
        {
            if (err != nullptr)
            {
                *err += "empty file: " + filepath + "\n";
            }
            return false;
        }
        out->resize(sz);
        if (!file->Read(out->data(), static_cast<int>(sz)))
        {
            if (err != nullptr)
            {
                *err += "File::Read failed: " + filepath + "\n";
            }
            return false;
        }
        return true;
    }
    return ReadWholeFileStd(filepath, out, err);
#endif
}

static bool AuroraFileExists(const std::string& abs_filename)
{
#if defined(__ANDROID__)
    if (g_GltfAAssetManager == nullptr)
    {
        return false;
    }
    const std::string rel = StripAssetsPrefixForAndroid(abs_filename);
    AAsset* asset =
        AAssetManager_open(g_GltfAAssetManager, rel.c_str(), AASSET_MODE_STREAMING);
    if (asset == nullptr)
    {
        return false;
    }
    AAsset_close(asset);
    return true;
#else
    if (GFileSys != nullptr && GFileSys->FileExist(abs_filename))
    {
        return true;
    }
    std::ifstream f(abs_filename.c_str());
    return f.good();
#endif
}

static bool AuroraGetFileSizeInBytes(size_t* filesize_out, std::string* err, const std::string& filepath)
{
#if defined(__ANDROID__)
    if (g_GltfAAssetManager == nullptr)
    {
        if (err != nullptr)
        {
            *err += "AAssetManager not set\n";
        }
        return false;
    }
    const std::string rel = StripAssetsPrefixForAndroid(filepath);
    AAsset* asset =
        AAssetManager_open(g_GltfAAssetManager, rel.c_str(), AASSET_MODE_STREAMING);
    if (asset == nullptr)
    {
        if (err != nullptr)
        {
            *err += "open failed for size: " + rel + "\n";
        }
        return false;
    }
    *filesize_out = static_cast<size_t>(AAsset_getLength(asset));
    AAsset_close(asset);
    return true;
#else
    if (GFileSys != nullptr && GFileSys->FileExist(filepath))
    {
        FilePtr file(GFileSys->OpenFile(filepath, true));
        if (!file)
        {
            if (err != nullptr)
            {
                *err += "OpenFile for size failed\n";
            }
            return false;
        }
        *filesize_out = file->Size();
        return true;
    }
    std::ifstream f(filepath.c_str(), std::ios::binary | std::ios::ate);
    if (!f)
    {
        if (err != nullptr)
        {
            *err += "cannot open for size: " + filepath + "\n";
        }
        return false;
    }
    const std::ifstream::pos_type sz = f.tellg();
    if (sz <= 0)
    {
        if (err != nullptr)
        {
            *err += "invalid file size: " + filepath + "\n";
        }
        return false;
    }
    *filesize_out = static_cast<size_t>(sz);
    return true;
#endif
}

static bool AuroraWriteWholeFile(std::string* err, const std::string& /*filepath*/,
                                 const std::vector<unsigned char>& /*contents*/, void* /*user_data*/)
{
    if (err != nullptr)
    {
        *err += "write not supported\n";
    }
    return false;
}

static bool GltfFileExists(const std::string& abs_filename, void* /*user_data*/)
{
    return AuroraFileExists(abs_filename);
}

static std::string GltfExpandFilePath(const std::string& filepath, void* /*user_data*/)
{
    return filepath;
}

static bool GltfReadWholeFile(std::vector<unsigned char>* out, std::string* err, const std::string& filepath,
                              void* /*user_data*/)
{
    return AuroraReadWholeFile(out, err, filepath);
}

static bool GltfGetFileSizeInBytes(size_t* filesize_out, std::string* err, const std::string& filepath,
                                   void* /*user_data*/)
{
    return AuroraGetFileSizeInBytes(filesize_out, err, filepath);
}

static bool GltfWriteWholeFile(std::string* err, const std::string& filepath,
                               const std::vector<unsigned char>& contents, void* user_data)
{
    return AuroraWriteWholeFile(err, filepath, contents, user_data);
}

static void SetupTinyGltfFs(tinygltf::TinyGLTF& loader)
{
    tinygltf::FsCallbacks fs;
    fs.FileExists = GltfFileExists;
    fs.ExpandFilePath = GltfExpandFilePath;
    fs.ReadWholeFile = GltfReadWholeFile;
    fs.WriteWholeFile = GltfWriteWholeFile;
    fs.GetFileSizeInBytes = GltfGetFileSizeInBytes;
    fs.user_data = nullptr;
    std::string fsErr;
    if (!loader.SetFsCallbacks(fs, &fsErr))
    {
        if (GLog != nullptr)
        {
            GLog->Error("TinyGLTF SetFsCallbacks: %s", fsErr.c_str());
        }
    }
}

static const uint8_t* AccessorBytePtr(const tinygltf::Model& model, const tinygltf::Accessor& accessor)
{
    const tinygltf::BufferView& bv = model.bufferViews[accessor.bufferView];
    const tinygltf::Buffer& buf = model.buffers[bv.buffer];
    return buf.data.data() + bv.byteOffset + accessor.byteOffset;
}

static bool CopyIndices(const tinygltf::Model& model, const tinygltf::Accessor& acc, std::vector<uint32_t>& out,
                        std::string& err)
{
    if (acc.sparse.isSparse)
    {
        err = "sparse indices not supported";
        return false;
    }
    if (acc.type != TINYGLTF_TYPE_SCALAR)
    {
        err = "indices accessor must be SCALAR";
        return false;
    }
    const tinygltf::BufferView& bv = model.bufferViews[acc.bufferView];
    const size_t count = acc.count;
    out.resize(count);
    const int32_t compSize = tinygltf::GetComponentSizeInBytes(static_cast<uint32_t>(acc.componentType));
    if (compSize != 2 && compSize != 4)
    {
        err = "unsupported index component size";
        return false;
    }
    size_t stride = bv.byteStride;
    if (stride == 0)
    {
        stride = static_cast<size_t>(compSize);
    }
    const uint8_t* base = AccessorBytePtr(model, acc);
    for (size_t i = 0; i < count; ++i)
    {
        const uint8_t* p = base + i * stride;
        if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT)
        {
            uint16 v = 0;
            std::memcpy(&v, p, sizeof(v));
            out[i] = v;
        }
        else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT)
        {
            uint32 v = 0;
            std::memcpy(&v, p, sizeof(v));
            out[i] = v;
        }
        else
        {
            err = "unsupported index component type";
            return false;
        }
    }
    return true;
}

static bool CopyFloat3(const tinygltf::Model& model, const tinygltf::Accessor& acc, Vector3f* out, std::string& err)
{
    if (acc.sparse.isSparse)
    {
        err = "sparse accessor not supported";
        return false;
    }
    if (acc.type != TINYGLTF_TYPE_VEC3 ||
        (acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT && acc.componentType != TINYGLTF_COMPONENT_TYPE_DOUBLE))
    {
        err = "POSITION/NORMAL must be VEC3 float or double";
        return false;
    }
    const tinygltf::BufferView& bv = model.bufferViews[acc.bufferView];
    const size_t count = acc.count;
    const int32_t compSize = tinygltf::GetComponentSizeInBytes(static_cast<uint32_t>(acc.componentType));
    size_t stride = bv.byteStride;
    if (stride == 0)
    {
        stride = static_cast<size_t>(compSize) * 3u;
    }
    const uint8_t* base = AccessorBytePtr(model, acc);
    for (size_t i = 0; i < count; ++i)
    {
        const uint8_t* p = base + i * stride;
        if (acc.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT)
        {
            float f[3];
            std::memcpy(f, p, sizeof(f));
            out[i] = Vector3f(f[0], f[1], f[2]);
        }
        else
        {
            double d[3];
            std::memcpy(d, p, sizeof(d));
            out[i] = Vector3f(static_cast<float>(d[0]), static_cast<float>(d[1]), static_cast<float>(d[2]));
        }
    }
    return true;
}

static bool CopyFloat2(const tinygltf::Model& model, const tinygltf::Accessor& acc, Vector2f* out, std::string& err)
{
    if (acc.sparse.isSparse)
    {
        err = "sparse accessor not supported";
        return false;
    }
    if (acc.type != TINYGLTF_TYPE_VEC2 ||
        (acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT && acc.componentType != TINYGLTF_COMPONENT_TYPE_DOUBLE))
    {
        err = "TEXCOORD must be VEC2 float or double";
        return false;
    }
    const tinygltf::BufferView& bv = model.bufferViews[acc.bufferView];
    const size_t count = acc.count;
    const int32_t compSize = tinygltf::GetComponentSizeInBytes(static_cast<uint32_t>(acc.componentType));
    size_t stride = bv.byteStride;
    if (stride == 0)
    {
        stride = static_cast<size_t>(compSize) * 2u;
    }
    const uint8_t* base = AccessorBytePtr(model, acc);
    for (size_t i = 0; i < count; ++i)
    {
        const uint8_t* p = base + i * stride;
        if (acc.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT)
        {
            float f[2];
            std::memcpy(f, p, sizeof(f));
            out[i] = Vector2f(f[0], f[1]);
        }
        else
        {
            double d[2];
            std::memcpy(d, p, sizeof(d));
            out[i] = Vector2f(static_cast<float>(d[0]), static_cast<float>(d[1]));
        }
    }
    return true;
}

static bool CopyFloat4(const tinygltf::Model& model, const tinygltf::Accessor& acc, Vector4f* out, std::string& err)
{
    if (acc.sparse.isSparse)
    {
        err = "sparse accessor not supported";
        return false;
    }
    if (acc.type != TINYGLTF_TYPE_VEC4 ||
        (acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT && acc.componentType != TINYGLTF_COMPONENT_TYPE_DOUBLE))
    {
        err = "TANGENT must be VEC4 float or double";
        return false;
    }
    const tinygltf::BufferView& bv = model.bufferViews[acc.bufferView];
    const size_t count = acc.count;
    const int32_t compSize = tinygltf::GetComponentSizeInBytes(static_cast<uint32_t>(acc.componentType));
    size_t stride = bv.byteStride;
    if (stride == 0)
    {
        stride = static_cast<size_t>(compSize) * 4u;
    }
    const uint8_t* base = AccessorBytePtr(model, acc);
    for (size_t i = 0; i < count; ++i)
    {
        const uint8_t* p = base + i * stride;
        if (acc.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT)
        {
            float f[4];
            std::memcpy(f, p, sizeof(f));
            out[i] = Vector4f(f[0], f[1], f[2], f[3]);
        }
        else
        {
            double d[4];
            std::memcpy(d, p, sizeof(d));
            out[i] = Vector4f(static_cast<float>(d[0]), static_cast<float>(d[1]), static_cast<float>(d[2]),
                              static_cast<float>(d[3]));
        }
    }
    return true;
}

}  // namespace

CGeometry* LoadGltfMesh(const std::string& resolvedPath, std::string* err)
{
    const std::string path = NormalizeSlashes(resolvedPath);
    std::string ext;
    const size_t dot = path.find_last_of('.');
    if (dot != std::string::npos)
    {
        ext = path.substr(dot + 1);
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    }

    tinygltf::Model model;
    tinygltf::TinyGLTF loader;
    SetupTinyGltfFs(loader);

    std::string warn;
    std::string loadErr;
    bool ok = false;
    if (ext == "glb")
    {
        ok = loader.LoadBinaryFromFile(&model, &loadErr, &warn, path);
    }
    else
    {
        ok = loader.LoadASCIIFromFile(&model, &loadErr, &warn, path);
    }

    if (!warn.empty() && GLog != nullptr)
    {
        GLog->Warning("glTF load warnings: %s", warn.c_str());
    }
    if (!ok)
    {
        if (err != nullptr)
        {
            *err = loadErr;
        }
        if (GLog != nullptr)
        {
            GLog->Error("LoadGltfMesh failed: %s", loadErr.c_str());
        }
        return nullptr;
    }

    if (model.meshes.empty())
    {
        const char* msg = "glTF has no meshes";
        if (err != nullptr)
        {
            *err = msg;
        }
        if (GLog != nullptr)
        {
            GLog->Error("%s", msg);
        }
        return nullptr;
    }

    const tinygltf::Mesh& mesh = model.meshes[0];
    if (mesh.primitives.empty())
    {
        const char* msg = "first mesh has no primitives";
        if (err != nullptr)
        {
            *err = msg;
        }
        return nullptr;
    }

    const tinygltf::Primitive& prim = mesh.primitives[0];
    if (prim.mode != TINYGLTF_MODE_TRIANGLES && prim.mode != -1)
    {
        const char* msg = "primitive mode must be TRIANGLES";
        if (err != nullptr)
        {
            *err = msg;
        }
        return nullptr;
    }

    if (prim.extensions.count("KHR_draco_mesh_compression") > 0)
    {
        const char* msg = "KHR_draco_mesh_compression not supported";
        if (err != nullptr)
        {
            *err = msg;
        }
        return nullptr;
    }

    auto posIt = prim.attributes.find("POSITION");
    if (posIt == prim.attributes.end())
    {
        const char* msg = "missing POSITION attribute";
        if (err != nullptr)
        {
            *err = msg;
        }
        return nullptr;
    }

    const int posAccIndex = posIt->second;
    if (posAccIndex < 0 || static_cast<size_t>(posAccIndex) >= model.accessors.size())
    {
        const char* msg = "invalid POSITION accessor";
        if (err != nullptr)
        {
            *err = msg;
        }
        return nullptr;
    }

    const tinygltf::Accessor& posAcc = model.accessors[static_cast<size_t>(posAccIndex)];
    const size_t numVertices = posAcc.count;
    if (numVertices == 0)
    {
        const char* msg = "zero vertices";
        if (err != nullptr)
        {
            *err = msg;
        }
        return nullptr;
    }

    if (prim.indices < 0)
    {
        const char* msg = "non-indexed primitives not supported";
        if (err != nullptr)
        {
            *err = msg;
        }
        return nullptr;
    }

    const tinygltf::Accessor& idxAcc = model.accessors[static_cast<size_t>(prim.indices)];
    const size_t numIndices = idxAcc.count;
    if (numIndices % 3 != 0)
    {
        const char* msg = "index count not multiple of 3";
        if (err != nullptr)
        {
            *err = msg;
        }
        return nullptr;
    }

    const size_t numTriangles = numIndices / 3;

    std::string convErr;
    std::vector<uint32_t> indices;
    if (!CopyIndices(model, idxAcc, indices, convErr))
    {
        if (err != nullptr)
        {
            *err = convErr;
        }
        return nullptr;
    }

    std::vector<Vector3f> positions(numVertices);
    if (!CopyFloat3(model, posAcc, positions.data(), convErr))
    {
        if (err != nullptr)
        {
            *err = convErr;
        }
        return nullptr;
    }

    std::vector<Vector3f> normals(numVertices);
    auto nIt = prim.attributes.find("NORMAL");
    if (nIt != prim.attributes.end() && nIt->second >= 0 &&
        static_cast<size_t>(nIt->second) < model.accessors.size())
    {
        if (!CopyFloat3(model, model.accessors[static_cast<size_t>(nIt->second)], normals.data(), convErr))
        {
            if (err != nullptr)
            {
                *err = convErr;
            }
            return nullptr;
        }
    }
    else
    {
        for (size_t i = 0; i < numVertices; ++i)
        {
            normals[i] = Vector3f(0.f, 1.f, 0.f);
        }
    }

    std::vector<Vector2f> uvs(numVertices);
    auto uvIt = prim.attributes.find("TEXCOORD_0");
    if (uvIt != prim.attributes.end() && uvIt->second >= 0 &&
        static_cast<size_t>(uvIt->second) < model.accessors.size())
    {
        if (!CopyFloat2(model, model.accessors[static_cast<size_t>(uvIt->second)], uvs.data(), convErr))
        {
            if (err != nullptr)
            {
                *err = convErr;
            }
            return nullptr;
        }
    }
    else
    {
        for (size_t i = 0; i < numVertices; ++i)
        {
            uvs[i] = Vector2f(0.f, 0.f);
        }
    }

    auto* geom = new CGeometry(static_cast<uint>(numVertices), static_cast<uint>(numTriangles));

    uint32* pIndex = reinterpret_cast<uint32*>(geom->AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT));
    for (size_t i = 0; i < numIndices; ++i)
    {
        pIndex[i] = indices[i];
    }

    Vector3f* pPos = reinterpret_cast<Vector3f*>(geom->AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3));
    std::memcpy(pPos, positions.data(), numVertices * sizeof(Vector3f));

    Vector3f* pNrm = reinterpret_cast<Vector3f*>(geom->AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3));
    std::memcpy(pNrm, normals.data(), numVertices * sizeof(Vector3f));

    Vector2f* pUv = reinterpret_cast<Vector2f*>(geom->AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2));
    std::memcpy(pUv, uvs.data(), numVertices * sizeof(Vector2f));

    auto tanIt = prim.attributes.find("TANGENT");
    if (tanIt != prim.attributes.end() && tanIt->second >= 0 &&
        static_cast<size_t>(tanIt->second) < model.accessors.size())
    {
        std::vector<Vector4f> tangents(numVertices);
        if (!CopyFloat4(model, model.accessors[static_cast<size_t>(tanIt->second)], tangents.data(), convErr))
        {
            delete geom;
            if (err != nullptr)
            {
                *err = convErr;
            }
            return nullptr;
        }
        Vector4f* pTan = reinterpret_cast<Vector4f*>(geom->AddStream(Vertex::USAGE_TANGENT, Vertex::TYPE_FLOAT4));
        std::memcpy(pTan, tangents.data(), numVertices * sizeof(Vector4f));
    }
    else
    {
        geom->ComputeTangentSpace();
    }

    MeshElement elem;
    elem.IndexStart = 0;
    elem.IndexCount = static_cast<int32>(numIndices);
    elem.MaterialSlot = 0;
    geom->mElements.push_back(elem);

    return geom;
}

}  // namespace Aurora
