#pragma once

#include "tinygltf/json.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace Aurora
{

struct AssetValidationReport
{
    bool valid = true;
    std::vector<std::string> errors;
    std::vector<std::string> warnings;

    nlohmann::json ToJson() const;
};

AssetValidationReport ValidateScenePresetJson(const nlohmann::json& doc, const std::filesystem::path& baseDir = {});
AssetValidationReport ValidateTextureGraphJson(const std::string& jsonText, bool tileable = false);

struct AssetPatchOp
{
    std::string op;   // "set" | "remove"
    std::string path; // dotted or slash-separated JSON path
    nlohmann::json value;
};

class AssetPatchJournal
{
public:
    static AssetPatchJournal& Get();

    AssetPatchJournal() = default;

    bool PatchJsonFile(const std::filesystem::path& filePath, std::string_view kind,
        const std::vector<AssetPatchOp>& ops, bool dryRun, nlohmann::json& outResult, std::string& error);
    bool Rollback(std::string_view token, nlohmann::json& outResult, std::string& error);

private:
    struct Entry
    {
        std::filesystem::path path;
        std::string previousContent;
    };

    std::uint64_t nextTokenId_ = 1;
    std::map<std::string, Entry, std::less<>> entries_;
};

} // namespace Aurora
