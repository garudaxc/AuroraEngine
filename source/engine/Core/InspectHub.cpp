#include "Core/InspectHub.h"

#include <charconv>

namespace Aurora
{
namespace
{

using nlohmann::json;

bool IsSeparator(char ch)
{
    return ch == '.' || ch == '/';
}

std::string_view TrimSeparators(std::string_view path)
{
    while (!path.empty() && IsSeparator(path.front()))
        path.remove_prefix(1);
    while (!path.empty() && IsSeparator(path.back()))
        path.remove_suffix(1);
    return path;
}

bool TraverseJson(const json& root, std::string_view subPath, json& outValue, std::string& error)
{
    const json* cursor = &root;
    std::string_view rest = TrimSeparators(subPath);
    while (!rest.empty())
    {
        std::size_t sep = 0;
        while (sep < rest.size() && !IsSeparator(rest[sep]))
            ++sep;
        const std::string_view token = rest.substr(0, sep);
        rest = (sep < rest.size()) ? rest.substr(sep + 1) : std::string_view{};
        if (token.empty())
            continue;

        if (cursor->is_object())
        {
            const std::string key(token);
            const auto it = cursor->find(key);
            if (it == cursor->end())
            {
                error = "Inspect path segment not found: " + key;
                return false;
            }
            cursor = &(*it);
        }
        else if (cursor->is_array())
        {
            std::size_t index = 0;
            const auto parsed = std::from_chars(token.data(), token.data() + token.size(), index);
            if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || index >= cursor->size())
            {
                error = "Inspect array index out of bounds or invalid: " + std::string(token);
                return false;
            }
            cursor = &((*cursor)[index]);
        }
        else
        {
            error = "Cannot traverse into scalar value at segment: " + std::string(token);
            return false;
        }
    }
    outValue = *cursor;
    return true;
}

} // namespace

InspectHub& InspectHub::Get()
{
    static InspectHub instance;
    return instance;
}

void InspectHub::Register(std::string path, std::string description, InspectProvider provider,
    InspectProjection projection)
{
    const std::string_view trimmed = TrimSeparators(path);
    if (trimmed.empty() || !provider)
        return;
    nodes_[std::string(trimmed)] = NodeEntry{std::move(description), std::move(provider), std::move(projection)};
}

bool InspectHub::Unregister(std::string_view path)
{
    const auto it = nodes_.find(TrimSeparators(path));
    if (it == nodes_.end())
        return false;
    nodes_.erase(it);
    return true;
}

std::vector<InspectNodeInfo> InspectHub::List() const
{
    std::vector<InspectNodeInfo> out;
    out.reserve(nodes_.size());
    for (const auto& [path, entry] : nodes_)
        out.push_back(InspectNodeInfo{path, entry.description});
    return out;
}

bool InspectHub::Query(std::string_view path, AgentDetailLevel detail, json& outValue, std::string& error) const
{
    const std::string_view trimmed = TrimSeparators(path);
    if (trimmed.empty())
    {
        json root = json::object();
        for (const auto& [nodePath, entry] : nodes_)
            root[nodePath] = entry.provider(detail);
        outValue = std::move(root);
        return true;
    }

    if (const auto exact = nodes_.find(trimmed); exact != nodes_.end())
    {
        outValue = exact->second.provider(detail);
        return true;
    }

    // Longest registered prefix match separated by '.' or '/'.
    const NodeEntry* bestEntry = nullptr;
    std::size_t bestLen = 0;
    for (const auto& [nodePath, entry] : nodes_)
    {
        if (nodePath.size() < trimmed.size() &&
            nodePath.size() > bestLen &&
            trimmed.substr(0, nodePath.size()) == nodePath &&
            IsSeparator(trimmed[nodePath.size()]))
        {
            bestEntry = &entry;
            bestLen = nodePath.size();
        }
    }

    if (!bestEntry)
    {
        error = "Unknown inspect path: " + std::string(trimmed);
        return false;
    }

    const auto subPath = TrimSeparators(trimmed.substr(bestLen + 1));
    const json base = bestEntry->projection ? bestEntry->projection(detail, subPath) : bestEntry->provider(detail);
    return TraverseJson(base, subPath, outValue, error);
}

} // namespace Aurora
