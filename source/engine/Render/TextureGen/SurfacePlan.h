#pragma once
#include "TexturePlan.h"
#include "tinygltf/json.hpp"
#include <set>

namespace Aurora::TextureGen
{
// Physical bindings. A target, including its whole mip chain, is an independent unit of reuse.
enum class Map : uint32_t { Base, Normal, Orm, Emissive, Count };
inline constexpr size_t NoStep = size_t(-1);
inline constexpr size_t MapCount = size_t(Map::Count);
inline constexpr const char* MapNames[MapCount] = {"base", "normal", "orm", "emissive"};

struct ImageSize
{
    uint32_t width = 1, height = 1;
    TextureOutput format = TextureOutput::RGBA8;
    uint32_t Levels() const;
    uint64_t Bytes(bool mips) const;
    bool operator==(const ImageSize& other) const
    {
        return width == other.width && height == other.height && format == other.format;
    }
};
struct SurfaceOutput
{
    ImageSize size;
    std::array<size_t,4> sources{NoStep,NoStep,NoStep,NoStep};
    std::string key;
    bool signedNormal = false;
    bool Active() const { return !key.empty(); }
};
struct SurfaceNode
{
    Step step;
    std::string key;
    size_t scratch = NoStep;
    std::filesystem::path external;
    ImageSize Size() const;
};
struct SurfaceChannel
{
    size_t node = NoStep;
    std::string source;
    uint32_t width = 1, height = 1;
};
struct SurfacePlan
{
    std::vector<SurfaceNode> nodes;
    std::map<std::string,SurfaceChannel> channels;
    std::map<std::string,size_t> named;
    std::set<std::string> required, missing, recipes;
    std::array<SurfaceOutput,MapCount> maps;
    std::vector<ImageSize> scratch;
    size_t dispatches = 0, sharedNodes = 0, mipDispatches = 0, packDispatches = 0;
    uint64_t temporaryBytes = 0, residentBytes = 0;
    float cutoff = 0;
    bool paint = false, hdr = false;
    std::string key;

    bool Has(const char* name) const { return channels.count(name) != 0; }
    size_t Work() const { return dispatches + packDispatches + mipDispatches; }
    uint32_t MaxEdge() const;
    nlohmann::json Describe(bool full) const;
    // Recompute use intervals after dependency remapping or a quality change.
    void Finalize();
    SurfacePlan Preview(uint32_t edge) const;
    SurfacePlan Branch(const std::string& name) const;
    std::vector<bool> RequiredNodes(unsigned targets) const;
};

std::string ContentKey(std::string_view data);
} // namespace Aurora::TextureGen
