#pragma once
#include "Core/AgentCommandScope.h"
namespace Aurora::Motion
{
class Runtime;
class Commands final : public AgentCommandScope
{
public:
    Commands(AgentServer& server, Runtime& runtime);
};
} // namespace Aurora::Motion
