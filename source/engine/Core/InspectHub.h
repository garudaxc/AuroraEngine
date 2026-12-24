#pragma once

#include "Core/AgentTypes.h"
#include "tinygltf/json.hpp"

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Aurora
{

using InspectProvider = std::function<nlohmann::json(AgentDetailLevel detail)>;
// Optional sparse root for nested reads. The hub still handles JSON traversal and array indices.
using InspectProjection = std::function<nlohmann::json(AgentDetailLevel, std::string_view subPath)>;

struct InspectNodeInfo
{
    std::string path;
    std::string description;
};

class InspectHub
{
public:
    static InspectHub& Get();

    InspectHub() = default;

    void Register(std::string path, std::string description, InspectProvider provider,
        InspectProjection projection = {});
    bool Unregister(std::string_view path);

    std::vector<InspectNodeInfo> List() const;
    bool Query(std::string_view path, AgentDetailLevel detail, nlohmann::json& outValue, std::string& error) const;

private:
    struct NodeEntry
    {
        std::string description;
        InspectProvider provider;
        InspectProjection projection;
    };

    std::map<std::string, NodeEntry, std::less<>> nodes_;
};

class ScopedInspectNode
{
public:
    ScopedInspectNode() = default;
    ScopedInspectNode(InspectHub& hub, std::string path, std::string description, InspectProvider provider,
        InspectProjection projection = {})
        : hub_(&hub), path_(std::move(path))
    {
        hub_->Register(path_, std::move(description), std::move(provider), std::move(projection));
    }
    ~ScopedInspectNode() { Reset(); }

    ScopedInspectNode(const ScopedInspectNode&) = delete;
    ScopedInspectNode& operator=(const ScopedInspectNode&) = delete;

    ScopedInspectNode(ScopedInspectNode&& other) noexcept
        : hub_(std::exchange(other.hub_, nullptr)), path_(std::move(other.path_))
    {
    }
    ScopedInspectNode& operator=(ScopedInspectNode&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            hub_ = std::exchange(other.hub_, nullptr);
            path_ = std::move(other.path_);
        }
        return *this;
    }

    void Reset()
    {
        if (hub_ && !path_.empty())
            hub_->Unregister(path_);
        hub_ = nullptr;
        path_.clear();
    }

private:
    InspectHub* hub_ = nullptr;
    std::string path_;
};

} // namespace Aurora
