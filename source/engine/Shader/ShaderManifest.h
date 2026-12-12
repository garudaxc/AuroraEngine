#pragma once

#include "Shader/ShaderAsset.h"

#include <filesystem>
#include <optional>

namespace Aurora
{

struct ShaderStageSource
{
    std::filesystem::path path;
    std::string entry;
};

struct ShaderManifest
{
    std::string id;
    std::string pass;
    std::filesystem::path path;
    std::optional<ShaderStageSource> vertex;
    std::optional<ShaderStageSource> pixel;
    std::optional<ShaderStageSource> compute;
    std::map<std::string, std::vector<float>> defaults;
};

bool IsShaderAssetId(const std::string& id);
void ValidateShaderAssetIdentity(const std::string& id, const std::string& pass);
ShaderManifest ReadShaderManifest(const std::filesystem::path& path);

} // namespace Aurora
