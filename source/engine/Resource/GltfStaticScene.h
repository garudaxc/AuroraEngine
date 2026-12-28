#pragma once

#include "Scene/AABB.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Aurora
{

enum class GltfAlphaMode : uint8_t
{
    Opaque = 0,
    Mask,
    Blend,
};

struct GltfStaticImage
{
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

struct GltfStaticMaterial
{
    std::string name;
    std::array<float, 4> baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallicFactor = 1.0f;
    float roughnessFactor = 1.0f;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    std::array<float, 3> emissiveFactor{0.0f, 0.0f, 0.0f};
    float alphaCutoff = 0.5f;
    GltfAlphaMode alphaMode = GltfAlphaMode::Opaque;
    bool doubleSided = false;

    int baseColorImage = -1;
    int metallicRoughnessImage = -1;
    int normalImage = -1;
    int occlusionImage = -1;
    int emissiveImage = -1;
};

struct GltfStaticVertex
{
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
    std::array<float, 4> tangent{};
    std::array<float, 2> uv0{};
};

struct GltfStaticSubMesh
{
    std::string name;
    std::string nodeName;
    std::uint32_t firstIndex = 0;
    std::uint32_t indexCount = 0;
    int materialIndex = -1;
    AABB bounds;
};

struct GltfStaticScene
{
    std::vector<GltfStaticVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<GltfStaticSubMesh> subMeshes;
    std::vector<GltfStaticMaterial> materials;
    std::vector<GltfStaticImage> images;
    AABB bounds;
};

bool LoadGltfStaticScene(const std::filesystem::path& path, GltfStaticScene& outScene, std::string& error);

// Retain the vertex/index data and material slots without decoding texture pixels.
bool LoadGltfStaticGeometry(const std::filesystem::path& path, GltfStaticScene& outScene, std::string& error);

} // namespace Aurora
