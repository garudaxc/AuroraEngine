#pragma once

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

struct SceneNode
{
    std::uint32_t id;
    std::optional<std::uint32_t> parent;
    std::string name;
    std::optional<std::uint32_t> meshId;
    std::string meshName;
    std::size_t triangleCount = 0;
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
    std::vector<SceneNode> nodes;
    std::vector<std::string> warnings;
};

std::optional<Scene> LoadFbx(const std::filesystem::path& path, std::string& error);

} // namespace FbxViewer
