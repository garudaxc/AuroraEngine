#pragma once

#include "SurfacePlan.h"
#include "Resource/TextureSource.h"
#include <array>
#include <filesystem>

namespace Aurora::TextureGen
{
// Platform-neutral, linear GPU payloads. Only complete sets are returned.
using SurfacePayload=std::array<TextureMipPayload,MapCount>;
struct SurfaceArchive
{
    SurfacePayload images;
    std::string source, warning;
    uint64_t fileBytes=0;
    double ioMs=0;
    bool Hit() const {return !source.empty();}
};

struct SurfaceStorage
{
    std::filesystem::path cache, library;
    uint64_t cacheBytes=512ull<<20;
    bool Enabled() const {return !cache.empty() || !library.empty();}
};

// Both functions perform CPU/file work only. Load checks the local cache, then
// the shipped library. A miss (including a corrupt artifact) is recoverable.
SurfaceArchive LoadSurfaceArchive(const SurfacePlan& plan,const SurfaceStorage& paths);
nlohmann::json SaveSurfaceArchive(const SurfacePlan& plan,const SurfacePayload& images,
                                   const std::filesystem::path& root,uint64_t cacheBytes=0);
} // namespace Aurora::TextureGen
