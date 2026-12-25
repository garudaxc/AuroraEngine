#pragma once

#include "Math/Vector.h"
#include "Render/TextureGen/TextureGraph.h"
#include "tinygltf/json.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Aurora::MeshGen
{

struct ProceduralTextureChannel
{
    TextureGraph graph;
    std::uint32_t width = 512;
    std::uint32_t height = 512;
    std::uint32_t seed = 42;
    bool tileable = true;
    TextureOutput format = TextureOutput::RGBA8;
    std::string sourceLabel; // Recipe name or "inline"/"shared_graph" for diagnostics
};

struct ProceduralMaterialDesc
{
    std::string name = "default";
    // sRGB [0..1] RGBA factor
    Vector4f baseColor{0.8f, 0.8f, 0.8f, 1.0f};
    float metallic = 0.0f;
    float roughness = 0.5f;
    // HDR RGB emissive factor (sRGB in [0..1], linear HDR > 1)
    Vector3f emissive = Vector3f::ZERO;
    float alphaCutoff = 0.0f;

    std::optional<ProceduralTextureChannel> baseColorTex;
    std::optional<ProceduralTextureChannel> normalTex;
    std::optional<ProceduralTextureChannel> roughnessTex;
    std::optional<ProceduralTextureChannel> metallicTex;
    std::optional<ProceduralTextureChannel> aoTex;
    std::optional<ProceduralTextureChannel> emissiveTex;
    std::optional<ProceduralTextureChannel> opacityTex;

    bool HasAnyTexture() const
    {
        return baseColorTex || normalTex || roughnessTex || metallicTex || aoTex || emissiveTex || opacityTex;
    }
};

struct ProceduralMaterialSet
{
    std::map<std::string, ProceduralMaterialDesc> slots;
    std::uint64_t contentHash = 0;

    const ProceduralMaterialDesc* Find(const std::string& slotName) const
    {
        if (const auto it = slots.find(slotName); it != slots.end())
            return &it->second;
        return nullptr;
    }
};

struct TextureRecipeInfo
{
    std::string name;
    std::filesystem::path path;
    std::string outputNode;
    std::size_t nodeCount = 0;
};

// Locates dev/data/texturegen relative to working directory or executable.
std::filesystem::path FindTextureRecipeDirectory();
std::vector<TextureRecipeInfo> ListBuiltinTextureRecipes();
nlohmann::json DescribeTextureSchema(bool full, const std::string& recipe = {}, const std::string& op = {});

// Validate arguments and extract just the selected node's dependencies before allocating GPU resources.
struct TexturePreviewRequest
{
    TextureGraph graph;
    TextureGenParams params;
    std::string channel;
    std::filesystem::path path;
    std::vector<std::pair<double, double>> uv;
};
TexturePreviewRequest ParseTexturePreview(const nlohmann::json& doc);

// Resolves a single material object JSON (scalar factors + textures/shared_graph) into ProceduralMaterialDesc.
bool ParseProceduralMaterial(const std::string& slotName,
    const nlohmann::json& doc,
    ProceduralMaterialDesc& outDesc,
    std::string& error);

// Resolves a map { "<slot>": { ... } } (or single material object mapped to "default").
bool ParseProceduralMaterialSet(const nlohmann::json& doc,
    ProceduralMaterialSet& outSet,
    std::string& error);

// Pure CPU validation of all referenced TextureGraphs (no GPU device needed).
bool ValidateProceduralMaterials(const nlohmann::json& doc, std::string& error,
    std::size_t* outTotalDispatches = nullptr, std::vector<std::string>* requiredInputs = nullptr);

// Validates a standalone TextureGraph JSON or recipe reference.
bool ValidateTextureGraphRequest(const nlohmann::json& doc, bool tileable,
    std::size_t& outDispatches, std::string& error, std::vector<std::string>* requiredInputs = nullptr);

} // namespace Aurora::MeshGen
