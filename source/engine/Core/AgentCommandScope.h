#pragma once
#include "Core/AgentServer.h"

namespace Aurora
{
// Register a feature only while its borrowed runtime is alive. The server
// outlives the scope and enforces permission and revision checks.
class AgentCommandScope
{
public:
    explicit AgentCommandScope(AgentServer& server) : server_(server) {}
    ~AgentCommandScope()
    {
        for (auto& name : names_)
            server_.UnregisterCommand(name);
    }
    AgentCommandScope(const AgentCommandScope&) = delete;
    AgentCommandScope& operator=(const AgentCommandScope&) = delete;

protected:
    using Json = nlohmann::json;
    using Permission = AgentPermission;
    using Handler = std::function<Json(const Json&, bool)>;
    void Add(const std::string& name, const char* description, AgentSchema schema, Permission permission, Handler handler)
    {
        server_.RegisterCommand(
            {name, name.substr(0, name.find('.')), description, std::move(schema), permission, true},
            [handler = std::move(handler), permission, name, server = &server_](const Json& p,
                                                                                const AgentRequestContext& ctx)
            {
                try
                {
                    auto result = handler(p, ctx.detail == AgentDetailLevel::Full);
                    if (permission == Permission::RuntimeMutate)
                        server->BumpRevision(name);
                    const bool truncated = result.is_object() && result.value("truncated", false);
                    return AgentResponse::Ok(std::move(result), ctx.detail, truncated);
                }
                catch (const std::exception& e)
                {
                    return AgentResponse::Fail("invalid_params", e.what());
                }
            });
        names_.push_back(name);
    }

private:
    AgentServer& server_;
    std::vector<std::string> names_;
};
} // namespace Aurora
