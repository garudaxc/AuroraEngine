#include "Core/CheckpointRegistry.h"

namespace Aurora
{
namespace
{
using nlohmann::json;

bool TryCapture(const std::string& domain, const CheckpointProvider& provider, json& data, std::string& error)
{
    try
    {
        data = provider.save();
        return true;
    }
    catch (const std::exception& e)
    {
        error = "Failed to save checkpoint domain '" + domain + "': " + e.what();
        return false;
    }
}

bool TryRestore(const CheckpointProvider& provider, const json& data, std::string& error)
{
    try
    {
        return provider.restore(data, error);
    }
    catch (const std::exception& e)
    {
        error = e.what();
        return false;
    }
}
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
        if (!TryCapture(domain, provider, stored.domainData[domain], error))
            return false;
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

    struct RestoreStep
    {
        std::string domain;
        CheckpointProvider provider;
        const json* saved;
        json before;
    };
    std::vector<RestoreStep> steps;
    using Phase = CheckpointProvider::Phase;
    for (const Phase phase : {Phase::Primary, Phase::Dependent})
    {
        for (const auto& [domain, data] : stored.domainData)
        {
            const auto it = providers_.find(domain);
            if (it == providers_.end())
            {
                if (phase == Phase::Primary)
                    skippedDomains.push_back(domain);
                continue;
            }
            if (it->second.restorePhase != phase)
                continue;
            steps.push_back({domain, it->second, &data, {}});
            if (!TryCapture(domain, it->second, steps.back().before, error))
                return false;
        }
    }

    for (const auto& step : steps)
    {
        std::string reason;
        if (!TryRestore(step.provider, *step.saved, reason))
        {
            error = "Failed to restore checkpoint domain '" + step.domain + "': " + reason;
            // Replacing a primary scene can invalidate *all* dependent caches,
            // including providers we had not reached. Rebind them after the scene.
            for (const auto& original : steps)
            {
                std::string failure;
                if (!TryRestore(original.provider, original.before, failure))
                    error += " | rollback failed for '" + original.domain + "': " + failure;
            }
            return false;
        }
        restoredDomains.push_back(step.domain);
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
