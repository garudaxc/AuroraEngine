#pragma once

#include "Shader/ShaderAsset.h"

#include <filesystem>
#include <memory>
#include <string>

namespace Aurora
{

class VulkanShaderAssets final : public IShaderAssetLibrary
{
public:
    VulkanShaderAssets();
    ~VulkanShaderAssets() override;
    bool OpenDirectory(const std::filesystem::path& root, std::string& error);
    bool OpenPack(const std::filesystem::path& path, std::string& error);
    bool Contains(const std::string& id) const override;
    std::shared_ptr<const ShaderAsset> Load(const std::string& id, std::string& error) override;

private:
    friend bool PublishShaderPackVulkan(const std::filesystem::path&, const std::filesystem::path&, std::string&);
    struct Storage;
    std::unique_ptr<Storage> storage_;
};

bool PublishShaderPackVulkan(const std::filesystem::path& root, const std::filesystem::path& output,
    std::string& error);

} // namespace Aurora
