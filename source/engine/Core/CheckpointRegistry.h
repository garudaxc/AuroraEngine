#pragma once

#include "tinygltf/json.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Aurora
{

struct CheckpointProvider
{
    // Components depending on restored scene objects run after the primary providers.
    enum class Phase { Primary, Dependent };
    std::function<nlohmann::json()> save;
    std::function<bool(const nlohmann::json&, std::string& error)> restore;
    Phase restorePhase = Phase::Primary;
};

class CheckpointRegistry
{
public:
    static CheckpointRegistry& Get();

    CheckpointRegistry() = default;

    void RegisterProvider(std::string domain, CheckpointProvider provider);
    bool UnregisterProvider(std::string_view domain);

    bool Save(const std::string& id, std::uint64_t frameIndex, std::uint64_t revision,
        nlohmann::json& outSummary, std::string& error);
    bool Restore(const std::string& id, nlohmann::json& outSummary, std::string& error);
    nlohmann::json List() const;
    bool Erase(std::string_view id);
    void ClearCheckpoints();

private:
    struct StoredCheckpoint
    {
        std::string id;
        std::uint64_t frameIndex = 0;
        std::uint64_t revision = 0;
        std::map<std::string, nlohmann::json> domainData;
    };

    std::map<std::string, CheckpointProvider, std::less<>> providers_;
    std::map<std::string, StoredCheckpoint, std::less<>> checkpoints_;
};

class ScopedCheckpointProvider
{
public:
    ScopedCheckpointProvider() = default;
    ScopedCheckpointProvider(CheckpointRegistry& registry, std::string domain, CheckpointProvider provider)
        : registry_(&registry), domain_(std::move(domain))
    {
        registry_->RegisterProvider(domain_, std::move(provider));
    }
    ~ScopedCheckpointProvider() { Reset(); }

    ScopedCheckpointProvider(const ScopedCheckpointProvider&) = delete;
    ScopedCheckpointProvider& operator=(const ScopedCheckpointProvider&) = delete;

    ScopedCheckpointProvider(ScopedCheckpointProvider&& other) noexcept
        : registry_(std::exchange(other.registry_, nullptr)), domain_(std::move(other.domain_))
    {
    }
    ScopedCheckpointProvider& operator=(ScopedCheckpointProvider&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            registry_ = std::exchange(other.registry_, nullptr);
            domain_ = std::move(other.domain_);
        }
        return *this;
    }

    void Reset()
    {
        if (registry_ && !domain_.empty())
            registry_->UnregisterProvider(domain_);
        registry_ = nullptr;
        domain_.clear();
    }

private:
    CheckpointRegistry* registry_ = nullptr;
    std::string domain_;
};

} // namespace Aurora
