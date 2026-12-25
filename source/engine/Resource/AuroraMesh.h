#pragma once

#include "Math/Vector.h"
#include "Resource/GltfStaticScene.h"
#include "Scene/AABB.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Aurora
{

inline constexpr char kAuroraMeshMagic[8] = {'A', 'U', 'R', 'M', '0', '0', '0', '1'};
inline constexpr std::uint32_t kAuroraMeshVersionV1 = 1u;
inline constexpr std::uint32_t kAuroraMeshFlagHasTangent = 1u << 0;
inline constexpr std::uint32_t kAuroraMeshMaxLods = 8u;

struct AuroraMeshHeaderV1
{
    char magic[8]{'A', 'U', 'R', 'M', '0', '0', '0', '1'};
    std::uint32_t version = kAuroraMeshVersionV1;
    std::uint32_t flags = kAuroraMeshFlagHasTangent;
    float boundsMin[3]{0.0f, 0.0f, 0.0f};
    float boundsMax[3]{0.0f, 0.0f, 0.0f};
    float boundingSphere[4]{0.0f, 0.0f, 0.0f, 0.0f}; // center.xyz, radius
    std::uint32_t lodCount = 0;
    std::uint32_t subMeshCount = 0;
    std::uint32_t materialSlotCount = 0;
    std::uint32_t totalVertexCount = 0;
    std::uint32_t totalIndexCount = 0;
};
static_assert(sizeof(AuroraMeshHeaderV1) == 76, "AuroraMeshHeaderV1 must remain 76 bytes.");

struct AuroraMeshLodRecord
{
    std::uint32_t firstSubMesh = 0;
    std::uint32_t subMeshCount = 0;
    std::uint32_t vertexOffset = 0;
    std::uint32_t vertexCount = 0;
    std::uint32_t indexOffset = 0;
    std::uint32_t indexCount = 0;
    float screenSizeThreshold = 1.0f;
    float geometricError = 0.0f;
};
static_assert(sizeof(AuroraMeshLodRecord) == 32, "AuroraMeshLodRecord must remain 32 bytes.");

struct AuroraMeshSubMeshRecord
{
    std::uint32_t firstIndex = 0; // Relative to owning LOD's indexOffset.
    std::uint32_t indexCount = 0;
    std::uint32_t materialSlot = 0;
    float boundsMin[3]{0.0f, 0.0f, 0.0f};
    float boundsMax[3]{0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(AuroraMeshSubMeshRecord) == 36, "AuroraMeshSubMeshRecord must remain 36 bytes.");
static_assert(sizeof(GltfStaticVertex) == 48, "GltfStaticVertex must remain 48 bytes.");

struct AuroraMeshData
{
    AABB bounds;
    Vector4f boundingSphere{0.0f, 0.0f, 0.0f, 0.0f};
    std::uint32_t flags = kAuroraMeshFlagHasTangent;
    std::uint32_t materialSlotCount = 1u;
    std::vector<AuroraMeshLodRecord> lods;
    std::vector<AuroraMeshSubMeshRecord> subMeshes;
    std::vector<GltfStaticVertex> vertices;
    std::vector<std::uint32_t> indices;
};

Vector4f ComputeAuroraMeshBoundingSphere(const std::vector<GltfStaticVertex>& vertices);
bool ValidateAuroraMeshData(const AuroraMeshData& mesh, std::string& error);
bool WriteAuroraMeshMemory(const AuroraMeshData& mesh, std::vector<std::uint8_t>& outBytes, std::string& error);
bool WriteAuroraMeshFile(const std::filesystem::path& path, const AuroraMeshData& mesh, std::string& error);
bool ReadAuroraMeshMemory(const std::uint8_t* bytes, std::size_t size, AuroraMeshData& outMesh, std::string& error);
bool ReadAuroraMeshFile(const std::filesystem::path& path, AuroraMeshData& outMesh, std::string& error);

} // namespace Aurora
