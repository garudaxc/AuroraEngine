#include "Core/AgentTypes.h"

namespace Aurora
{
AgentSchema::AgentSchema(nlohmann::json value)
    : cached_(std::make_shared<const nlohmann::json>(std::move(value)))
{
}

AgentSchema::AgentSchema(const AgentSchema& other)
    : text_(other.text_), factory_(other.factory_), cached_(std::atomic_load(&other.cached_))
{
}

AgentSchema& AgentSchema::operator=(const AgentSchema& other)
{
    return *this = AgentSchema(other);
}

const nlohmann::json& AgentSchema::Get() const
{
    // Reflected action descriptors can be read concurrently by different hosts.
    // Publish only a complete tree and keep it alive for the descriptor's lifetime.
    auto value = std::atomic_load(&cached_);
    if (!value)
    {
        auto parsed = std::make_shared<const nlohmann::json>(
            factory_ ? factory_() : nlohmann::json::parse(text_));
        if (std::atomic_compare_exchange_strong(&cached_, &value, parsed))
            return *parsed;
    }
    return *value;
}
} // namespace Aurora
