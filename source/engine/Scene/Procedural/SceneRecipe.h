#pragma once

#include "tinygltf/json.hpp"
#include <filesystem>
#include <string>

namespace Aurora
{
// Resolve both recipe and PNG masks against the trusted host directory. Throws on
// missing files, absolute names and links outside that directory.
std::filesystem::path ResolveEffectMaskFile(const std::filesystem::path& directory, const std::string& name);

// The host supplies its own resolved file paths in stable role order. The recipe
// records content fingerprints, never a list of files for the loader to open.
bool BuildSceneRecipe(const nlohmann::json& scene, const nlohmann::json& hostFiles,
                      nlohmann::json& result, std::string& error, const std::filesystem::path& effectDirectory = {});
bool VerifySceneRecipe(const nlohmann::json& scene, const nlohmann::json& recipe,
                       const nlohmann::json& hostFiles, std::string& error,
                       const std::filesystem::path& effectDirectory = {});
}
