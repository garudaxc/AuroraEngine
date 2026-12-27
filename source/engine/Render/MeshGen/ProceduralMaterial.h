#pragma once

#include "Math/Vector.h"
#include "Render/TextureGen/SurfacePlan.h"
#include "tinygltf/json.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Aurora::MeshGen
{

struct ProceduralMaterialDesc
{
    std::string name = "default";
    std::string variant;
    // sRGB [0..1] RGBA factor
    Vector4f baseColor{0.8f, 0.8f, 0.8f, 1.0f};
    float metallic = 0.0f;
    float roughness = 0.5f;
    // HDR RGB emissive factor (sRGB in [0..1], linear HDR > 1)
    Vector3f emissive = Vector3f::ZERO;
    float alphaCutoff = 0.0f;

    Vector4f paintTint{1,1,1,1}; // Linear; alpha selects paint mode.
    Vector4f effects{0,0,0,0}; // axis, convex, concave, occlusion
    unsigned requiredMasks = 0;
    std::shared_ptr<const TextureGen::SurfacePlan> surface;
    std::map<std::string,std::shared_ptr<const ProceduralMaterialDesc>> variants;
    bool HasAnyTexture() const { return surface && !surface->channels.empty(); }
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
    std::shared_ptr<const TextureGen::SurfacePlan> surface;
    TextureGen::Map output = TextureGen::Map::Base;
    uint32_t mip = 0;
    TextureGenParams params;
    std::string channel;
    std::filesystem::path path;
    std::vector<std::pair<double, double>> uv;
};
TexturePreviewRequest ParseTexturePreview(const nlohmann::json& doc);

nlohmann::json BuiltinTextureRecipe(const std::string& name);
// The same asset parser is used by scene transactions, serialization and the renderer.
bool LooksLikeSingleMaterial(const nlohmann::json& doc);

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
    std::size_t* outTotalDispatches = nullptr, std::vector<std::string>* requiredInputs = nullptr, nlohmann::json* plans = nullptr, bool full = false,
    std::vector<std::string>* missingInputs = nullptr);

// Validates a standalone TextureGraph JSON or recipe reference.
bool ValidateTextureGraphRequest(const nlohmann::json& doc, bool tileable,
    std::size_t& outDispatches, std::string& error, std::vector<std::string>* requiredInputs = nullptr);

} // namespace Aurora::MeshGen
