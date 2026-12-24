#pragma once

#include "Core/AgentTypes.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace Aurora
{

class CheckpointRegistry;
class EventDispatcher;
class InputInjector;
class InspectHub;
struct FramePixels;

struct AgentHostHooks
{
    std::function<bool(float dt)> stepOneFrame;
    std::function<bool(FramePixels& outPixels, bool includeUi, std::string& error)> captureFrame;
    std::function<bool(FramePixels& pixels, const std::filesystem::path& output, std::string& error)> savePng;
    std::filesystem::path defaultOutputDir;
    std::function<void()> requestQuit;
    std::function<nlohmann::json()> queryHostInfo;
    std::function<std::pair<int, int>()> queryViewportSize;
    std::function<bool(std::string& error)> renderDiagnosticFrame;
    std::function<nlohmann::json(std::string_view kind, const nlohmann::json& doc,
        const std::string& rawText, const std::filesystem::path& baseDir, bool tileable)> validateAsset;
    std::function<bool(const std::filesystem::path& filePath, std::string_view kind,
        const nlohmann::json& ops, bool dryRun, nlohmann::json& outResult, std::string& error)> patchAsset;
    std::function<bool(std::string_view token, nlohmann::json& outResult, std::string& error)> rollbackAsset;
    InspectHub* inspectHub = nullptr;
    CheckpointRegistry* checkpoints = nullptr;
    InputInjector* inputInjector = nullptr;
    EventDispatcher* eventDispatcher = nullptr;
};

class AgentServer
{
public:
    AgentServer();

    void SetMode(AgentMode mode);
    AgentMode Mode() const;

    void SetHostHooks(AgentHostHooks hooks);
    void ClearHostHooks();

    std::uint64_t Revision() const;
    std::uint64_t BumpRevision(std::string_view reason = {});
    bool HasRenderDiagnosticFrame() const { return static_cast<bool>(hostHooks_.renderDiagnosticFrame); }
    bool RenderDiagnosticFrame(std::string& error) const;

    void RegisterCommand(AgentCommandSpec spec, AgentCommandHandler handler);
    bool UnregisterCommand(std::string_view name);
    void RegisterAlias(std::string aliasName, std::string targetName);
    bool UnregisterAlias(std::string_view aliasName);

    nlohmann::json DispatchEnvelope(const nlohmann::json& requestEnvelope);

private:
    struct CommandEntry
    {
        AgentCommandSpec spec;
        AgentCommandHandler handler;
    };

    void RegisterBuiltinCommands();
    InspectHub& ActiveInspectHub() const;
    CheckpointRegistry& ActiveCheckpoints() const;
    InputInjector& ActiveInputInjector() const;
    EventDispatcher* ActiveEventDispatcher() const;
    nlohmann::json BuildSuccessEnvelope(const AgentResponse& response) const;
    nlohmann::json BuildErrorEnvelope(const AgentError& error) const;

    AgentMode mode_ = AgentMode::ReadOnly;
    std::uint64_t revision_ = 1;
    std::string lastRevisionReason_;
    AgentHostHooks hostHooks_;
    std::map<std::string, CommandEntry, std::less<>> commands_;
    std::map<std::string, std::string, std::less<>> aliases_;
};

AgentServer& GetAgentServer();

} // namespace Aurora
