#pragma once

#include "Shader/ShaderAsset.h"

#include <filesystem>
#include <memory>
#include <string>

namespace Aurora
{

inline constexpr char ShadowCasterPassDX11[] = "ShadowCaster";
inline constexpr char HdrForwardPassDX11[] = "ForwardHDR";
inline constexpr char FullscreenPassDX11[] = "Fullscreen";
inline constexpr char ComputePassDX11[] = "Compute";

using ShaderScopeDX11 = ShaderScope;
using ShaderResourceKindDX11 = ShaderResourceKind;
using ShaderFieldDX11 = ShaderField;
using ShaderBufferDX11 = ShaderBuffer;
using ShaderStageDX11 = ShaderStageBinary;
using ShaderAssetDX11 = ShaderAsset;

class ShaderAssetsDX11 : public IShaderAssetLibrary
{
public:
    ShaderAssetsDX11();
    ~ShaderAssetsDX11() override;
    bool OpenSources(const std::filesystem::path& root, std::string& error);
    bool OpenPack(const std::filesystem::path& path, std::string& error);
    bool Contains(const std::string& id) const override;
    std::shared_ptr<const ShaderAsset> Load(const std::string& id, std::string& error) override;

private:
    friend bool PublishShaderPackDX11(const std::filesystem::path&, const std::filesystem::path&, std::string&);
    bool OpenSources(const std::filesystem::path& root, std::string& error, bool debugInfo);
    struct Storage;
    std::unique_ptr<Storage> storage_;
};

bool PublishShaderPackDX11(const std::filesystem::path& root, const std::filesystem::path& output, std::string& error);

} // namespace Aurora
