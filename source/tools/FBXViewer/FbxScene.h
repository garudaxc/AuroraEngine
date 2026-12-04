#pragma once

#include "FbxAnimation.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace FbxViewer
{

struct Vertex
{
    std::array<float, 3> position;
    std::array<float, 3> normal;
};

using Uv = std::array<float, 2>;
using Direction = std::array<float, 3>;
using VertexColor = std::array<float, 4>;

struct CornerDirections
{
    // Empty if the FBX has no attribute stream. An empty direction marks an invalid corner.
    std::vector<Direction> corners;
    std::size_t validCount = 0;
};

struct UvSet
{
    std::string name;
    // One entry per emitted triangle corner, in draw order.
    std::vector<std::optional<Uv>> corners;
    Uv min{};
    Uv max{};
    std::size_t validCount = 0;
    CornerDirections tangents;
    CornerDirections bitangents;

    void Append(std::optional<Uv> uv);
};

struct TextureImage
{
    int width = 0;
    int height = 0;
    std::vector<unsigned char> rgba;
};

struct TextureReference
{
    std::string original;
    std::string uvSet;
    std::vector<std::filesystem::path> attempted;
    std::filesystem::path resolved;
    std::optional<std::size_t> image;
    const char* status = "none";
    unsigned channel = 0;
};

struct ScalarMap
{
    std::optional<float> factor;
    TextureReference texture;
    bool invertTexture = false;
};

struct Material
{
    std::string name;
    std::array<float, 3> color;
    TextureReference texture;
    TextureReference normalMap;
    ScalarMap metallic;
    ScalarMap roughness;
};

struct SceneNode
{
    std::uint32_t id;
    std::optional<std::uint32_t> parent;
    std::string name;
    std::optional<std::uint32_t> meshId;
    std::string meshName;
    std::size_t triangleCount = 0;
    std::size_t firstIndex = 0;
    std::size_t sourceVertexCount = 0;
    std::array<double, 3> boundsMin{};
    std::array<double, 3> boundsMax{};
    std::vector<UvSet> uvSets;
    std::vector<std::optional<VertexColor>> vertexColors;
    std::size_t validColorCount = 0;
    std::vector<std::optional<std::size_t>> materialSlots;
    std::optional<FbxSkinMesh> skin;
    bool isBone = false;
    int animationJoint = -1;
    Aurora::Matrix4<double> nodeToWorld{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    Aurora::Matrix4<double> nodeToParent = nodeToWorld;
};

struct TextureUv
{
    std::optional<std::size_t> index;
    const char* issue = nullptr;
};

struct DrawRange
{
    std::size_t node;
    std::size_t firstIndex;
    std::size_t indexCount;
    std::optional<std::size_t> materialSlot;
    std::optional<std::size_t> materialUv;
    const char* uvIssue = nullptr;
    TextureUv normalUv, metallicUv, roughnessUv;
};

struct Scene
{
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::array<double, 3> boundsMin;
    std::array<double, 3> boundsMax;
    // Positions are relative to this origin to preserve local precision.
    std::array<double, 3> vertexOrigin{};
    std::size_t meshCount = 0;
    std::size_t meshInstanceCount = 0;
    std::size_t sourceVertexCount = 0;
    std::size_t uvSetCount = 0;
    std::vector<SceneNode> nodes;
    std::vector<std::string> warnings;
    std::vector<Material> materials;
    std::vector<TextureImage> images;
    std::vector<DrawRange> ranges;
    std::shared_ptr<const FbxAnimationRig> rig;
};

std::array<double, 3> BoundsSize(const std::array<double, 3>& min, const std::array<double, 3>& max);
std::string LowerExtension(const std::filesystem::path& path);
const char* DecodeImage(const std::filesystem::path& path, TextureImage& image);
void ResolveMaterialUv(const SceneNode& node, const Material& material, DrawRange& range);
std::optional<Scene> LoadFbx(const std::filesystem::path& path, std::string& error);

} // namespace FbxViewer
