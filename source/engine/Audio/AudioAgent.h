#pragma once
#include "Core/AgentCommandScope.h"
namespace Aurora::Audio
{
class Mixer;
class Commands final : public AgentCommandScope
{
public:
    Commands(AgentServer& server, Mixer& mixer);
};
} // namespace Aurora::Audio
