#pragma once

#include "Shader/ShaderValue.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Aurora
{

inline constexpr char ShadowCasterPass[] = "ShadowCaster";
inline constexpr char HdrForwardPass[] = "ForwardHDR";
inline constexpr char FullscreenPass[] = "Fullscreen";
inline constexpr char ComputePass[] = "Compute";

enum class ShaderScope { View, Material, Draw };

enum class ShaderResourceKind
{
    Texture,
    Sampler,
    TextureCube,
    StructuredBuffer,
    ByteAddressBuffer,
    RWByteAddressBuffer,
    RWStructuredBuffer,
    RWTexture2D,
    AccelerationStructure,
    Texture2DArray,
};

struct ShaderField
{
    std::string name;
    uint32_t offset = 0;
    ShaderValueType type = ShaderValueType::Float;
    bool rowMajor = false;
};

struct ShaderBuffer
{
    ShaderScope scope = ShaderScope::View;
    uint32_t slot = 0;
    uint32_t size = 0;
    std::vector<ShaderField> fields;
};

struct ShaderResource
{
    std::string name;
    ShaderResourceKind kind = ShaderResourceKind::Texture;
    uint32_t slot = 0;
};

struct ShaderStageBinary
{
    std::vector<uint8_t> bytecode;
    std::vector<ShaderBuffer> buffers;
    std::vector<ShaderResource> resources;
};

struct ShaderAsset
{
    std::string id;
    std::string pass;
    ShaderStageBinary vertex;
    ShaderStageBinary pixel;
    ShaderStageBinary compute;
    std::map<std::string, std::vector<float>> materialDefaults;
};

class IShaderAssetLibrary
{
public:
    virtual ~IShaderAssetLibrary() = default;
    virtual bool Contains(const std::string& id) const = 0;
    virtual std::shared_ptr<const ShaderAsset> Load(const std::string& id, std::string& error) = 0;
};

std::unique_ptr<IShaderAssetLibrary> OpenShaderAssets(const std::filesystem::path& root,
    const std::filesystem::path& pack, std::string& error);

} // namespace Aurora
