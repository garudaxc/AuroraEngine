#include "Core/stdheader.h"
#include "Resource/AuroraMesh.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace Aurora
{
namespace
{

bool IsFinite3(const float v[3])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool IsFinite4(const float v[4])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && std::isfinite(v[3]);
}

} // namespace

Vector4f ComputeAuroraMeshBoundingSphere(const std::vector<GltfStaticVertex>& vertices)
{
    if (vertices.empty())
        return Vector4f(0.0f, 0.0f, 0.0f, 0.0f);

    AABB box;
    for (const auto& v : vertices)
        box.Merge(Vector3f(v.position[0], v.position[1], v.position[2]));
    const Vector3f center = (box.vMin + box.vMax) * 0.5f;
    float maxRadiusSq = 0.0f;
    for (const auto& v : vertices)
    {
        const Vector3f d(v.position[0] - center.x, v.position[1] - center.y, v.position[2] - center.z);
        const float rSq = d.LengthSQ();
        if (std::isfinite(rSq) && rSq > maxRadiusSq)
            maxRadiusSq = rSq;
    }
    return Vector4f(center.x, center.y, center.z, std::sqrt(maxRadiusSq));
}

bool ValidateAuroraMeshData(const AuroraMeshData& mesh, std::string& error)
{
    error.clear();
    if (mesh.lods.empty() || mesh.lods.size() > kAuroraMeshMaxLods)
    {
        error = "AuroraMesh lodCount must be in [1, 8].";
        return false;
    }
    if (mesh.subMeshes.empty())
    {
        error = "AuroraMesh requires at least one submesh.";
        return false;
    }
    if (mesh.vertices.empty() || mesh.indices.empty())
    {
        error = "AuroraMesh requires non-empty vertices and indices.";
        return false;
    }
    if (mesh.materialSlotCount == 0)
    {
        error = "AuroraMesh materialSlotCount must be at least 1.";
        return false;
    }
    if (mesh.vertices.size() > (std::numeric_limits<std::uint32_t>::max)() ||
        mesh.indices.size() > (std::numeric_limits<std::uint32_t>::max)())
    {
        error = "AuroraMesh exceeds 32-bit vertex or index count limits.";
        return false;
    }

    const std::size_t totalVerts = mesh.vertices.size();
    const std::size_t totalIndices = mesh.indices.size();
    const std::size_t totalSubs = mesh.subMeshes.size();

    for (std::size_t lodIdx = 0; lodIdx < mesh.lods.size(); ++lodIdx)
    {
        const auto& lod = mesh.lods[lodIdx];
        if (lod.subMeshCount == 0 || lod.vertexCount == 0 || lod.indexCount < 3 || (lod.indexCount % 3) != 0)
        {
            error = "AuroraMesh LOD " + std::to_string(lodIdx) + " has empty or non-triangle geometry.";
            return false;
        }
        if (static_cast<std::size_t>(lod.firstSubMesh) > totalSubs ||
            static_cast<std::size_t>(lod.subMeshCount) > totalSubs - static_cast<std::size_t>(lod.firstSubMesh))
        {
            error = "AuroraMesh LOD " + std::to_string(lodIdx) + " submesh range exceeds subMeshCount.";
            return false;
        }
        if (static_cast<std::size_t>(lod.vertexOffset) > totalVerts ||
            static_cast<std::size_t>(lod.vertexCount) > totalVerts - static_cast<std::size_t>(lod.vertexOffset))
        {
            error = "AuroraMesh LOD " + std::to_string(lodIdx) + " vertex range exceeds totalVertexCount.";
            return false;
        }
        if (static_cast<std::size_t>(lod.indexOffset) > totalIndices ||
            static_cast<std::size_t>(lod.indexCount) > totalIndices - static_cast<std::size_t>(lod.indexOffset))
        {
            error = "AuroraMesh LOD " + std::to_string(lodIdx) + " index range exceeds totalIndexCount.";
            return false;
        }
        if (!std::isfinite(lod.screenSizeThreshold) || lod.screenSizeThreshold < 0.0f ||
            !std::isfinite(lod.geometricError) || lod.geometricError < 0.0f)
        {
            error = "AuroraMesh LOD " + std::to_string(lodIdx) + " has invalid screenSizeThreshold or geometricError.";
            return false;
        }

        for (std::uint32_t s = 0; s < lod.subMeshCount; ++s)
        {
            const auto& sub = mesh.subMeshes[static_cast<std::size_t>(lod.firstSubMesh) + s];
            if (sub.indexCount < 3 || (sub.indexCount % 3) != 0)
            {
                error = "AuroraMesh submesh has invalid triangle indexCount.";
                return false;
            }
            if (static_cast<std::size_t>(sub.firstIndex) > static_cast<std::size_t>(lod.indexCount) ||
                static_cast<std::size_t>(sub.indexCount) >
                    static_cast<std::size_t>(lod.indexCount) - static_cast<std::size_t>(sub.firstIndex))
            {
                error = "AuroraMesh submesh index range exceeds owning LOD indexCount.";
                return false;
            }
            if (sub.materialSlot >= mesh.materialSlotCount)
            {
                error = "AuroraMesh submesh materialSlot exceeds materialSlotCount.";
                return false;
            }
            if (!IsFinite3(sub.boundsMin) || !IsFinite3(sub.boundsMax))
            {
                error = "AuroraMesh submesh bounds contain non-finite values.";
                return false;
            }
        }

        const std::size_t idxEnd = static_cast<std::size_t>(lod.indexOffset) + lod.indexCount;
        for (std::size_t i = lod.indexOffset; i < idxEnd; ++i)
        {
            if (mesh.indices[i] >= lod.vertexCount)
            {
                error = "AuroraMesh LOD " + std::to_string(lodIdx) + " contains out-of-range vertex index.";
                return false;
            }
        }
    }

    return true;
}

bool WriteAuroraMeshMemory(const AuroraMeshData& mesh, std::vector<std::uint8_t>& outBytes, std::string& error)
{
    outBytes.clear();
    if (!ValidateAuroraMeshData(mesh, error))
        return false;

    AABB bounds = mesh.bounds;
    if (bounds.vMin.x > bounds.vMax.x || bounds.vMin.y > bounds.vMax.y || bounds.vMin.z > bounds.vMax.z)
    {
        bounds.Reset();
        for (const auto& v : mesh.vertices)
            bounds.Merge(Vector3f(v.position[0], v.position[1], v.position[2]));
    }
    Vector4f sphere = mesh.boundingSphere;
    if (!(std::isfinite(sphere.w) && sphere.w > 0.0f &&
            std::isfinite(sphere.x) && std::isfinite(sphere.y) && std::isfinite(sphere.z)))
    {
        sphere = ComputeAuroraMeshBoundingSphere(mesh.vertices);
    }

    AuroraMeshHeaderV1 header{};
    std::memcpy(header.magic, kAuroraMeshMagic, sizeof(kAuroraMeshMagic));
    header.version = kAuroraMeshVersionV1;
    header.flags = mesh.flags;
    header.boundsMin[0] = bounds.vMin.x;
    header.boundsMin[1] = bounds.vMin.y;
    header.boundsMin[2] = bounds.vMin.z;
    header.boundsMax[0] = bounds.vMax.x;
    header.boundsMax[1] = bounds.vMax.y;
    header.boundsMax[2] = bounds.vMax.z;
    header.boundingSphere[0] = sphere.x;
    header.boundingSphere[1] = sphere.y;
    header.boundingSphere[2] = sphere.z;
    header.boundingSphere[3] = sphere.w;
    header.lodCount = static_cast<std::uint32_t>(mesh.lods.size());
    header.subMeshCount = static_cast<std::uint32_t>(mesh.subMeshes.size());
    header.materialSlotCount = mesh.materialSlotCount;
    header.totalVertexCount = static_cast<std::uint32_t>(mesh.vertices.size());
    header.totalIndexCount = static_cast<std::uint32_t>(mesh.indices.size());

    const std::size_t lodBytes = mesh.lods.size() * sizeof(AuroraMeshLodRecord);
    const std::size_t subBytes = mesh.subMeshes.size() * sizeof(AuroraMeshSubMeshRecord);
    const std::size_t vertBytes = mesh.vertices.size() * sizeof(GltfStaticVertex);
    const std::size_t idxBytes = mesh.indices.size() * sizeof(std::uint32_t);
    const std::size_t totalBytes = sizeof(AuroraMeshHeaderV1) + lodBytes + subBytes + vertBytes + idxBytes;

    outBytes.resize(totalBytes);
    std::size_t cursor = 0;
    auto append = [&](const void* src, std::size_t n) {
        if (n > 0)
        {
            std::memcpy(outBytes.data() + cursor, src, n);
            cursor += n;
        }
    };
    append(&header, sizeof(header));
    append(mesh.lods.data(), lodBytes);
    append(mesh.subMeshes.data(), subBytes);
    append(mesh.vertices.data(), vertBytes);
    append(mesh.indices.data(), idxBytes);
    return true;
}

bool WriteAuroraMeshFile(const std::filesystem::path& path, const AuroraMeshData& mesh, std::string& error)
{
    std::vector<std::uint8_t> bytes;
    if (!WriteAuroraMeshMemory(mesh, bytes, error))
        return false;
    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        error = "Could not open .mesh file for writing: " + path.u8string();
        return false;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out)
    {
        error = "Failed writing .mesh file: " + path.u8string();
        return false;
    }
    return true;
}

bool ReadAuroraMeshMemory(const std::uint8_t* bytes, std::size_t size, AuroraMeshData& outMesh, std::string& error)
{
    error.clear();
    outMesh = {};

    if (!bytes || size < sizeof(AuroraMeshHeaderV1))
    {
        error = "AuroraMesh buffer is smaller than header.";
        return false;
    }

    AuroraMeshHeaderV1 header{};
    std::memcpy(&header, bytes, sizeof(header));
    if (std::memcmp(header.magic, kAuroraMeshMagic, sizeof(kAuroraMeshMagic)) != 0)
    {
        error = "Invalid AuroraMesh file signature (expected AURM0001).";
        return false;
    }
    if (header.version != kAuroraMeshVersionV1)
    {
        error = "Unsupported AuroraMesh version: " + std::to_string(header.version);
        return false;
    }
    if (header.lodCount == 0 || header.lodCount > kAuroraMeshMaxLods ||
        header.subMeshCount == 0 || header.materialSlotCount == 0 ||
        header.totalVertexCount == 0 || header.totalIndexCount == 0)
    {
        error = "AuroraMesh header has zero or out-of-range counts.";
        return false;
    }
    if (!IsFinite3(header.boundsMin) || !IsFinite3(header.boundsMax) || !IsFinite4(header.boundingSphere) ||
        header.boundingSphere[3] < 0.0f)
    {
        error = "AuroraMesh header bounds or bounding sphere are invalid.";
        return false;
    }

    auto checkedMul = [](std::uint64_t a, std::uint64_t b, std::uint64_t& out) -> bool {
        if (b != 0 && a > (std::numeric_limits<std::uint64_t>::max)() / b)
            return false;
        out = a * b;
        return true;
    };
    auto checkedAdd = [](std::uint64_t a, std::uint64_t b, std::uint64_t& out) -> bool {
        if (a > (std::numeric_limits<std::uint64_t>::max)() - b)
            return false;
        out = a + b;
        return true;
    };

    std::uint64_t lodBytes = 0, subBytes = 0, vertBytes = 0, idxBytes = 0;
    std::uint64_t expectedBytes = sizeof(AuroraMeshHeaderV1);
    if (!checkedMul(header.lodCount, sizeof(AuroraMeshLodRecord), lodBytes) ||
        !checkedMul(header.subMeshCount, sizeof(AuroraMeshSubMeshRecord), subBytes) ||
        !checkedMul(header.totalVertexCount, sizeof(GltfStaticVertex), vertBytes) ||
        !checkedMul(header.totalIndexCount, sizeof(std::uint32_t), idxBytes) ||
        !checkedAdd(expectedBytes, lodBytes, expectedBytes) ||
        !checkedAdd(expectedBytes, subBytes, expectedBytes) ||
        !checkedAdd(expectedBytes, vertBytes, expectedBytes) ||
        !checkedAdd(expectedBytes, idxBytes, expectedBytes) ||
        expectedBytes > static_cast<std::uint64_t>(size))
    {
        error = "AuroraMesh payload is truncated or overflows buffer bounds.";
        return false;
    }

    AuroraMeshData parsed;
    parsed.flags = header.flags;
    parsed.materialSlotCount = header.materialSlotCount;
    parsed.bounds = AABB(
        Vector3f(header.boundsMin[0], header.boundsMin[1], header.boundsMin[2]),
        Vector3f(header.boundsMax[0], header.boundsMax[1], header.boundsMax[2]));
    parsed.boundingSphere = Vector4f(
        header.boundingSphere[0], header.boundingSphere[1], header.boundingSphere[2], header.boundingSphere[3]);
    parsed.lods.resize(header.lodCount);
    parsed.subMeshes.resize(header.subMeshCount);
    parsed.vertices.resize(header.totalVertexCount);
    parsed.indices.resize(header.totalIndexCount);

    std::size_t cursor = sizeof(AuroraMeshHeaderV1);
    auto readInto = [&](void* dst, std::size_t n) {
        if (n > 0)
        {
            std::memcpy(dst, bytes + cursor, n);
            cursor += n;
        }
    };
    readInto(parsed.lods.data(), static_cast<std::size_t>(lodBytes));
    readInto(parsed.subMeshes.data(), static_cast<std::size_t>(subBytes));
    readInto(parsed.vertices.data(), static_cast<std::size_t>(vertBytes));
    readInto(parsed.indices.data(), static_cast<std::size_t>(idxBytes));

    if (!ValidateAuroraMeshData(parsed, error))
        return false;

    outMesh = std::move(parsed);
    return true;
}

bool ReadAuroraMeshFile(const std::filesystem::path& path, AuroraMeshData& outMesh, std::string& error)
{
    error.clear();
    outMesh = {};
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
    {
        error = "Could not open .mesh file: " + path.u8string();
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size <= 0)
    {
        error = ".mesh file is empty: " + path.u8string();
        return false;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size))
    {
        error = "Could not read .mesh file: " + path.u8string();
        return false;
    }
    return ReadAuroraMeshMemory(bytes.data(), bytes.size(), outMesh, error);
}

} // namespace Aurora
