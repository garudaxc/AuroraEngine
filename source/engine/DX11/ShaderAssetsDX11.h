#pragma once

#include "Shader/ShaderValue.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

inline constexpr char ShadowCasterPassDX11[] = "ShadowCaster";
inline constexpr char HdrForwardPassDX11[] = "ForwardHDR";
inline constexpr char FullscreenPassDX11[] = "Fullscreen";
inline constexpr char ComputePassDX11[] = "Compute";

enum class ShaderScopeDX11 { View, Material, Draw };
enum class ShaderResourceKindDX11
{
    Texture,
    Sampler,
    TextureCube,
    StructuredBuffer,
    ByteAddressBuffer,
    RWByteAddressBuffer,
    RWStructuredBuffer,
};

struct ShaderFieldDX11
{
    std::string name;
    uint32_t offset = 0;
    ShaderValueType type = ShaderValueType::Float;
    bool rowMajor = false;
};

struct ShaderBufferDX11
{
    ShaderScopeDX11 scope = ShaderScopeDX11::View;
    uint32_t slot = 0;
    uint32_t size = 0;
    std::vector<ShaderFieldDX11> fields;
};

struct ShaderResourceDX11
{
    std::string name;
    ShaderResourceKindDX11 kind = ShaderResourceKindDX11::Texture;
    uint32_t slot = 0;
};

struct ShaderStageDX11
{
    std::vector<uint8_t> bytecode;
    std::vector<ShaderBufferDX11> buffers;
    std::vector<ShaderResourceDX11> resources;
};

struct ShaderAssetDX11
{
    std::string id;
    std::string pass;
    ShaderStageDX11 vertex;
    ShaderStageDX11 pixel;
    ShaderStageDX11 compute;
    std::map<std::string, std::vector<float>> materialDefaults;
};

class ShaderAssetsDX11
{
public:
    ShaderAssetsDX11();
    ~ShaderAssetsDX11();
    bool OpenSources(const std::filesystem::path& root, std::string& error);
    bool OpenPack(const std::filesystem::path& path, std::string& error);
    bool Contains(const std::string& id) const;
    std::shared_ptr<const ShaderAssetDX11> Load(const std::string& id, std::string& error);

private:
    friend bool PublishShaderPackDX11(const std::filesystem::path&, const std::filesystem::path&, std::string&);
    struct Storage;
    std::unique_ptr<Storage> storage_;
};

bool PublishShaderPackDX11(const std::filesystem::path& root, const std::filesystem::path& output, std::string& error);

} // namespace Aurora
