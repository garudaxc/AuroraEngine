#include "Core/stdheader.h"
#include "Render/Textures/GpuTextureCache.h"
#include "Render/RHI/Renderer.h"
#include "Resource/Ktx2Loader.h"

#include <algorithm>
#include <cctype>

namespace Aurora
{

std::uint64_t GpuTextureCache::EstimateTextureBytes(const Texture* texture)
{
    if (!texture)
        return 0;
    const Texture::Desc& desc = texture->GetDesc();
    const uint layers = texture->GetType() == Texture::TP_CUBE ? 6u : (desc.nDepth > 1 ? desc.nDepth : 1u);
    return static_cast<std::uint64_t>(
        Surface::ComputeMipChainSize(desc.nFormat, desc.nWidth, desc.nHeight, desc.nMipLevels, layers));
}

std::string GpuTextureCache::NormalizeKey(const std::filesystem::path& path, std::string_view tag)
{
    std::error_code ec;
    const std::filesystem::path normalized = std::filesystem::weakly_canonical(path, ec);
    std::string key = (ec ? path.lexically_normal() : normalized).generic_u8string();
#if defined(_WIN32)
    std::transform(key.begin(), key.end(), key.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
    if (!tag.empty())
    {
        key.push_back('|');
        key.append(tag.data(), tag.size());
    }
    return key;
}

void GpuTextureCache::SyncDeviceGeneration()
{
    const std::uint64_t gen = GRenderDevice ? GRenderDevice->GetDeviceGeneration() : 0;
    if (gen != deviceGeneration_)
    {
        entries_.clear();
        deviceGeneration_ = gen;
    }
}

std::shared_ptr<Texture> GpuTextureCache::Find(const std::string& key)
{
    SyncDeviceGeneration();
    const auto it = entries_.find(key);
    if (it != entries_.end() && it->second)
    {
        ++cacheHits_;
        return it->second;
    }
    return {};
}

bool GpuTextureCache::Contains(const Texture* texture) const
{
    if (!texture)
        return false;
    for (const auto& [_, tex] : entries_)
    {
        if (tex.get() == texture)
            return true;
    }
    return false;
}

std::shared_ptr<Texture> GpuTextureCache::Put(const std::string& key, std::unique_ptr<Texture> texture)
{
    SyncDeviceGeneration();
    if (!texture || key.empty())
        return {};
    std::shared_ptr<Texture> shared(std::move(texture));
    entries_[key] = shared;
    return shared;
}

std::shared_ptr<Texture> GpuTextureCache::GetOrLoadKtx2(const std::filesystem::path& path, std::string& error)
{
    SyncDeviceGeneration();
    const std::string key = NormalizeKey(path, "ktx2");
    if (const auto it = entries_.find(key); it != entries_.end() && it->second)
    {
        ++cacheHits_;
        error.clear();
        return it->second;
    }
    ++cacheMisses_;
    std::unique_ptr<Texture> loaded = LoadKtx2Texture(path, error);
    if (!loaded)
        return {};
    std::shared_ptr<Texture> shared(std::move(loaded));
    entries_[key] = shared;
    return shared;
}

void GpuTextureCache::Clear()
{
    entries_.clear();
    cacheHits_ = 0;
    cacheMisses_ = 0;
}

void GpuTextureCache::PruneUnreferenced()
{
    for (auto it = entries_.begin(); it != entries_.end(); )
    {
        if (!it->second || it->second.use_count() <= 1)
            it = entries_.erase(it);
        else
            ++it;
    }
}

GpuTextureCacheStats GpuTextureCache::Stats() const
{
    GpuTextureCacheStats stats;
    stats.cacheHits = cacheHits_;
    stats.cacheMisses = cacheMisses_;
    for (const auto& [_, tex] : entries_)
    {
        if (!tex)
            continue;
        const std::uint64_t bytes = EstimateTextureBytes(tex.get());
        ++stats.cachedTextures;
        stats.totalVramBytes += bytes;
        if (Surface::IsCompressed(tex->GetDesc().nFormat))
        {
            ++stats.compressedTextures;
            stats.compressedVramBytes += bytes;
        }
    }
    return stats;
}

} // namespace Aurora
