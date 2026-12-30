#pragma once

#include "Resource/Texture.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>

namespace Aurora
{

struct GpuTextureCacheStats
{
    std::uint32_t cachedTextures = 0;
    std::uint32_t compressedTextures = 0;
    std::uint64_t totalVramBytes = 0;
    std::uint64_t compressedVramBytes = 0;
    std::uint64_t cacheHits = 0;
    std::uint64_t cacheMisses = 0;
    std::uint32_t trackedExternalTextures = 0;
    std::uint64_t trackedExternalVramBytes = 0;
};

class GpuTextureCache
{
public:
    static std::uint64_t EstimateTextureBytes(const Texture* texture);
    static std::string NormalizeKey(const std::filesystem::path& path, std::string_view tag = {});

    std::shared_ptr<Texture> GetOrLoadKtx2(const std::filesystem::path& path, std::string& error);
    std::shared_ptr<Texture> Put(const std::string& key, std::unique_ptr<Texture> texture);
    std::shared_ptr<Texture> Find(const std::string& key);
    bool Contains(const Texture* texture) const;

    void Clear();
    void PruneUnreferenced();
    GpuTextureCacheStats Stats() const;

private:
    void SyncDeviceGeneration();

    std::uint64_t deviceGeneration_ = 0;
    std::uint64_t cacheHits_ = 0;
    std::uint64_t cacheMisses_ = 0;
    std::unordered_map<std::string, std::shared_ptr<Texture>> entries_;
};

} // namespace Aurora
