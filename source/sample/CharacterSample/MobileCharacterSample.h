#pragma once

#include <filesystem>
#include <string>

namespace Aurora
{
class AgentServer;
struct TouchEvent;
}

namespace CharacterSample
{
// The Android host owns the device, GUI frame, presentation and readback.
// All calls run on its worker thread, including Agent-injected touches.
bool Start(const std::filesystem::path& assetsDir, const std::string& demo,
    Aurora::AgentServer* agent, std::string& error);
void Stop(bool keepSession = true);
void Touch(const Aurora::TouchEvent& event);
void CancelTouches();
void Update(float dt);
bool Render(bool includeUi, std::string& error);
}
