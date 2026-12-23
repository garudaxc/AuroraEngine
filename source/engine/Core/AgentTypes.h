#pragma once

#include "tinygltf/json.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Aurora
{

enum class AgentPermission : std::uint8_t
{
    ReadOnly = 0,
    RuntimeMutate = 1,
    AssetPersist = 2,
    ProcessControl = 3,
};

enum class AgentMode : std::uint8_t
{
    ReadOnly = 0,
    Dev = 1,
};

enum class AgentDetailLevel : std::uint8_t
{
    Summary = 0,
    Full = 1,
};

struct AgentError
{
    std::string code;
    std::string message;
    std::string hint;
    nlohmann::json details;
};

struct AgentResponse
{
    bool ok = true;
    nlohmann::json result = nlohmann::json::object();
    AgentError error;
    AgentDetailLevel detail = AgentDetailLevel::Summary;
    bool truncated = false;
    std::vector<std::string> omitted;

    static AgentResponse Ok(nlohmann::json value,
        AgentDetailLevel detailLevel = AgentDetailLevel::Summary,
        bool isTruncated = false,
        std::vector<std::string> omittedFields = {})
    {
        AgentResponse response;
        response.ok = true;
        response.result = std::move(value);
        response.detail = detailLevel;
        response.truncated = isTruncated;
        response.omitted = std::move(omittedFields);
        return response;
    }

    static AgentResponse Fail(std::string code,
        std::string message,
        std::string hint = {},
        nlohmann::json details = {})
    {
        AgentResponse response;
        response.ok = false;
        response.error.code = std::move(code);
        response.error.message = std::move(message);
        response.error.hint = std::move(hint);
        response.error.details = std::move(details);
        return response;
    }
};

struct AgentRequestContext
{
    AgentDetailLevel detail = AgentDetailLevel::Summary;
    std::optional<std::uint64_t> expectedRevision;
    std::uint64_t currentRevision = 0;
    std::uint64_t currentFrame = 0;
};

struct AgentCommandSpec
{
    std::string name;
    std::string category;
    std::string summary;
    nlohmann::json paramsSchema = nlohmann::json::object();
    AgentPermission permission = AgentPermission::ReadOnly;
    bool supportsDetailLevel = false;
};

using AgentCommandHandler = std::function<AgentResponse(const nlohmann::json& params, const AgentRequestContext& ctx)>;

inline const char* AgentPermissionName(AgentPermission permission)
{
    switch (permission)
    {
    case AgentPermission::ReadOnly: return "read_only";
    case AgentPermission::RuntimeMutate: return "runtime_mutate";
    case AgentPermission::AssetPersist: return "asset_persist";
    case AgentPermission::ProcessControl: return "process_control";
    }
    return "read_only";
}

inline const char* AgentModeName(AgentMode mode)
{
    return mode == AgentMode::Dev ? "dev" : "readonly";
}

inline const char* AgentDetailLevelName(AgentDetailLevel detail)
{
    return detail == AgentDetailLevel::Full ? "full" : "summary";
}

} // namespace Aurora
