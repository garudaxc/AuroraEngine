#pragma once

#include "FbxScene.h"
#include "TextureChannelScript.h"

#include <map>
#include <mutex>
#include <regex>

namespace FbxViewer
{

enum PbrInput : std::size_t
{
    RouteBase, RouteNormal, RouteMetallic, RouteRoughness, RouteOpacity, RouteEmissive, RouteAo, PbrInputCount
};
inline constexpr std::array<const char*, PbrInputCount> PbrInputNames{
    "baseColor", "normal", "metallic", "roughness", "opacity", "emissive", "ao"};
using RouteSlot = std::pair<std::size_t, std::size_t>;
using RouteParameters = std::map<RouteSlot, std::vector<ChannelScript::Value>>;

struct TextureRouteInput
{
    std::string name;
    std::optional<std::size_t> imported;
    std::string fileRegex;
    std::optional<std::regex> matcher;
    std::optional<ChannelScript::Value> fallback;
    bool srgb = false;
};

struct TextureRouteParameter
{
    std::string name;
    ChannelScript::Value initial;
    float min = 0.0f;
    float max = 1.0f;
};

struct TextureRoutePreset
{
    std::string name;
    std::string script;
    std::map<std::string, std::string> materialAliases;
    std::vector<TextureRouteInput> inputs;
    std::vector<TextureRouteParameter> parameters;
    ChannelScript::Program program;
    bool masked = false;
    float cutoff = 0.5f;
    std::optional<std::size_t> cutoffParameter;
    std::optional<std::array<unsigned, 2>> resolution;
};

std::shared_ptr<const TextureRoutePreset> LoadTextureRoutePreset(const std::filesystem::path& path, std::string& error);

struct TextureRouteSource
{
    std::shared_ptr<const TextureImage> image;
    std::string key;
    std::filesystem::path path;
};

struct TextureRouteDraw
{
    std::optional<RouteSlot> slot;
    std::optional<std::array<float, 3>> baseColor;
    std::string material;
    std::array<TextureRouteSource, 4> imported;
    bool hasUv0 = false;
    std::optional<float> metallic, roughness;
    unsigned metallicChannel = 0, roughnessChannel = 0;
    bool invertRoughness = false;
};

struct TextureRouteRequest
{
    std::filesystem::path modelPath;
    std::shared_ptr<const TextureRoutePreset> preset;
    RouteParameters overrides;
    std::vector<TextureRouteDraw> draws;
};

struct RoutedPixels
{
    unsigned width = 0, height = 0, channels = 0;
    std::vector<std::uint16_t> pixels;
};

struct RoutedCpuDraw
{
    std::array<std::shared_ptr<const RoutedPixels>, PbrInputCount> images;
    float cutoff = 0.0f;
    std::string diagnostic;
    std::string sources;
};

struct TextureRouteResult
{
    std::vector<RoutedCpuDraw> draws;
    std::string error;
};

class TextureRouteCache
{
public:
    TextureRouteResult Generate(const TextureRouteRequest& request) noexcept;

private:
    struct Entry
    {
        std::shared_ptr<const RoutedPixels> image;
        std::uint64_t lastUse;
    };

    struct SourceEntry
    {
        std::filesystem::file_time_type modified;
        std::uintmax_t size;
        std::shared_ptr<const TextureImage> image;
        std::string key;
        std::uint64_t lastUse;
    };

    std::shared_ptr<const RoutedPixels> Find(const std::string& key);
    void Store(std::string key, std::shared_ptr<const RoutedPixels> image);
    TextureRouteSource ReadSource(const std::filesystem::path& path);

    std::mutex mutex_;
    std::map<std::string, Entry> images_;
    std::map<std::filesystem::path, SourceEntry> sources_;
    std::size_t imageBytes_ = 0, sourceBytes_ = 0;
    std::uint64_t age_ = 0;
};

} // namespace FbxViewer
