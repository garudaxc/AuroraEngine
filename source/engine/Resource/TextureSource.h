#pragma once

#include "Core/stdheader.h"
#include "Resource/Texture.h"
#include "tinygltf/json.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Aurora
{

enum class TextureSourceKind : std::uint8_t
{
    Constant = 0,
    File = 1,
    CatalogAsset = 2,
    Procedural = 3,
};

enum class TextureChannelRole : std::uint8_t
{
    Albedo = 0,
    Normal = 1,
    Orm = 2,
    Height = 3,
    Splat = 4,
    Raw = 5,
};

struct TextureSourceSpec
{
    TextureSourceKind kind = TextureSourceKind::Constant;
    std::string path;
    std::string assetId;
    TextureChannelRole channel = TextureChannelRole::Albedo;
    std::string proceduralRecipe; // Leave empty for an uncached generator.
    nlohmann::json proceduralParams = nlohmann::json::object();
    std::array<float, 4> constantValue{1.0f, 1.0f, 1.0f, 1.0f};
    bool flipNormalY = false;
    uint32 rawWidth = 0;
    uint32 rawHeight = 0;

    std::string BuildCacheKey() const;
};

struct TextureTargetSpec
{
    uint32 width = 0;   // 0 = keep source width
    uint32 height = 0;  // 0 = keep source height
    Surface::Format targetFormat = Surface::FMT_R8G8B8A8;
    bool generateMips = true;
    bool isSrgb = false;
    bool isNormalMap = false;
    bool isSplatWeights = false;
    bool flipNormalY = false;
};

// Thread-safe immutable CPU mip payload passed between ITextureSource, AsyncBlockCompressor, and GPU upload.
struct TextureMipPayload
{
    uint32 width = 0;
    uint32 height = 0;
    uint32 mipLevels = 0;
    Surface::Format format = Surface::FMT_NULL;
    std::vector<std::vector<uint8_t>> mips;

    bool IsValid() const;
    std::uint64_t TotalBytes() const;
};

class ITextureSource
{
public:
    virtual ~ITextureSource() = default;
    virtual TextureSourceKind Kind() const = 0;
    // Empty keys bypass the compression cache and always run ProducePayload.
    virtual std::string CacheKey() const = 0;
    // Returns true only when initial pixel generation requires main-thread GPU access (e.g. GPU TextureGen readback).
    virtual bool RequiresMainThreadProduce() const { return false; }
    virtual bool ProducePayload(TextureMipPayload& outPayload,
        const TextureTargetSpec& target,
        std::atomic<bool>& cancelled,
        std::string& error) const = 0;
};

using ProceduralTexturePayloadFn = std::function<bool(
    const TextureSourceSpec& spec,
    const TextureTargetSpec& target,
    TextureMipPayload& outPayload,
    std::atomic<bool>& cancelled,
    std::string& error)>;

class ConstantTextureSource final : public ITextureSource
{
public:
    explicit ConstantTextureSource(const std::array<float, 4>& rgba = {1.0f, 1.0f, 1.0f, 1.0f});

    TextureSourceKind Kind() const override { return TextureSourceKind::Constant; }
    std::string CacheKey() const override;
    bool ProducePayload(TextureMipPayload& outPayload,
        const TextureTargetSpec& target,
        std::atomic<bool>& cancelled,
        std::string& error) const override;

private:
    std::array<float, 4> rgba_;
};

class FileTextureSource final : public ITextureSource
{
public:
    explicit FileTextureSource(std::filesystem::path filePath,
        bool flipNormalY = false,
        uint32 rawWidth = 0,
        uint32 rawHeight = 0);

    TextureSourceKind Kind() const override { return TextureSourceKind::File; }
    std::string CacheKey() const override;
    bool ProducePayload(TextureMipPayload& outPayload,
        const TextureTargetSpec& target,
        std::atomic<bool>& cancelled,
        std::string& error) const override;

private:
    std::filesystem::path filePath_;
    bool flipNormalY_ = false;
    uint32 rawWidth_ = 0;
    uint32 rawHeight_ = 0;
};

class CatalogSurfaceSource final : public ITextureSource
{
public:
    CatalogSurfaceSource(std::string assetId,
        TextureChannelRole channel,
        const std::array<float, 4>& fallbackConstant = {1.0f, 1.0f, 1.0f, 1.0f});

    TextureSourceKind Kind() const override { return TextureSourceKind::CatalogAsset; }
    std::string CacheKey() const override;
    bool ProducePayload(TextureMipPayload& outPayload,
        const TextureTargetSpec& target,
        std::atomic<bool>& cancelled,
        std::string& error) const override;

private:
    std::string assetId_;
    TextureChannelRole channel_ = TextureChannelRole::Albedo;
    std::array<float, 4> fallbackConstant_{1.0f, 1.0f, 1.0f, 1.0f};
};

class ProceduralTextureSource final : public ITextureSource
{
public:
    ProceduralTextureSource(TextureSourceSpec spec,
        ProceduralTexturePayloadFn generator,
        bool requiresMainThread = false);

    TextureSourceKind Kind() const override { return TextureSourceKind::Procedural; }
    std::string CacheKey() const override { return cacheKey_; }
    bool RequiresMainThreadProduce() const override { return requiresMainThread_; }
    bool ProducePayload(TextureMipPayload& outPayload,
        const TextureTargetSpec& target,
        std::atomic<bool>& cancelled,
        std::string& error) const override;

private:
    TextureSourceSpec spec_;
    ProceduralTexturePayloadFn generator_;
    bool requiresMainThread_ = false;
    std::string cacheKey_;
};

// Serialization helpers for TextureSourceSpec.
const char* TextureSourceKindName(TextureSourceKind kind);
bool ParseTextureSourceKind(std::string_view text, TextureSourceKind& outKind);
const char* TextureChannelRoleName(TextureChannelRole role);
bool ParseTextureChannelRole(std::string_view text, TextureChannelRole& outRole);
nlohmann::json SerializeTextureSourceSpec(const TextureSourceSpec& spec);
bool ParseTextureSourceSpec(const nlohmann::json& value, TextureSourceSpec& outSpec, std::string& error);

// Factory constructing an ITextureSource from declarative spec.
std::shared_ptr<ITextureSource> CreateTextureSourceFromSpec(const TextureSourceSpec& spec,
    ProceduralTexturePayloadFn proceduralGenerator = {},
    bool proceduralRequiresMainThread = false);

// Shared deterministic CPU image processing utilities.
uint32 ComputeMipLevelCount(uint32 width, uint32 height);
void ResizeRgba8Bilinear(const uint8_t* src, uint32 srcW, uint32 srcH,
    uint32 dstW, uint32 dstH,
    bool isSrgb, bool isNormalMap, bool isSplatWeights,
    std::vector<uint8_t>& outRgba);
void ResizeR16UnormBilinear(const uint16_t* src, uint32 srcW, uint32 srcH,
    uint32 dstW, uint32 dstH,
    std::vector<uint16_t>& outR16);
void BuildRgba8MipChain(std::vector<uint8_t> baseMip0, uint32 width, uint32 height,
    bool isSrgb, bool isNormalMap, bool isSplatWeights,
    std::vector<std::vector<uint8_t>>& outMips);

} // namespace Aurora
