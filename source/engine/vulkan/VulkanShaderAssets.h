#pragma once

#include "Shader/ShaderAsset.h"

#include <filesystem>

namespace Aurora
{

class VulkanShaderAssets final : public IShaderAssetLibrary
{
public:
    explicit VulkanShaderAssets(std::filesystem::path root) : root_(std::move(root)) {}
    bool Contains(const std::string& id) const override;
    std::shared_ptr<const ShaderAsset> Load(const std::string& id, std::string& error) override;

private:
    std::filesystem::path root_;
};

} // namespace Aurora
