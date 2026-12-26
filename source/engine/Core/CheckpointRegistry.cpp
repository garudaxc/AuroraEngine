#include "Core/CheckpointRegistry.h"

namespace Aurora
{
namespace
{
using nlohmann::json;
} // namespace

CheckpointRegistry& CheckpointRegistry::Get()
{
    static CheckpointRegistry instance;
    return instance;
}

void CheckpointRegistry::RegisterProvider(std::string domain, CheckpointProvider provider)
{
    if (domain.empty() || !provider.save || !provider.restore)
        return;
    providers_[std::move(domain)] = std::move(provider);
}

bool CheckpointRegistry::UnregisterProvider(std::string_view domain)
{
    const auto it = providers_.find(domain);
    if (it == providers_.end())
        return false;
    providers_.erase(it);
    return true;
}

bool CheckpointRegistry::Save(const std::string& id, std::uint64_t frameIndex, std::uint64_t revision,
    json& outSummary, std::string& error)
{
    if (id.empty())
    {
        error = "Checkpoint id must be nonempty.";
        return false;
    }

    StoredCheckpoint stored;
    stored.id = id;
    stored.frameIndex = frameIndex;
    stored.revision = revision;

    json domains = json::array();
    for (const auto& [domain, provider] : providers_)
    {
        stored.domainData[domain] = provider.save();
        domains.push_back(domain);
    }

    checkpoints_[id] = std::move(stored);
    outSummary = json{
        {"id", id},
        {"frame_index", frameIndex},
        {"revision", revision},
        {"domains", std::move(domains)},
    };
    return true;
}

bool CheckpointRegistry::Restore(const std::string& id, json& outSummary, std::string& error)
{
    const auto found = checkpoints_.find(id);
    if (found == checkpoints_.end())
    {
        error = "Unknown checkpoint id: " + id;
        return false;
    }

    const StoredCheckpoint& stored = found->second;
    json restoredDomains = json::array();
    json skippedDomains = json::array();

    using Phase = CheckpointProvider::Phase;
    for (const Phase phase : {Phase::Primary, Phase::Dependent})
    {
        for (const auto& [domain, data] : stored.domainData)
        {
            const auto provIt = providers_.find(domain);
            if (provIt == providers_.end())
            {
                if (phase == Phase::Primary)
                    skippedDomains.push_back(domain);
                continue;
            }
            if (provIt->second.restorePhase != phase)
                continue;
            std::string restoreError;
            if (!provIt->second.restore(data, restoreError))
            {
                error = "Failed to restore checkpoint domain '" + domain + "': " + restoreError;
                return false;
            }
            restoredDomains.push_back(domain);
        }
    }

    outSummary = json{
        {"id", stored.id},
        {"saved_frame_index", stored.frameIndex},
        {"saved_revision", stored.revision},
        {"restored_domains", std::move(restoredDomains)},
        {"skipped_domains", std::move(skippedDomains)},
    };
    return true;
}

json CheckpointRegistry::List() const
{
    json items = json::array();
    for (const auto& [id, stored] : checkpoints_)
    {
        json domains = json::array();
        for (const auto& [domain, _] : stored.domainData)
            domains.push_back(domain);
        items.push_back(json{
            {"id", id},
            {"frame_index", stored.frameIndex},
            {"revision", stored.revision},
            {"domains", std::move(domains)},
        });
    }
    return items;
}

bool CheckpointRegistry::Erase(std::string_view id)
{
    const auto it = checkpoints_.find(id);
    if (it == checkpoints_.end())
        return false;
    checkpoints_.erase(it);
    return true;
}

void CheckpointRegistry::ClearCheckpoints()
{
    checkpoints_.clear();
}

} // namespace Aurora
