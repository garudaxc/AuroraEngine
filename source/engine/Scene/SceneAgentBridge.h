#pragma once

#include "Core/AgentServer.h"
#include "Core/CheckpointRegistry.h"
#include "Core/InspectHub.h"
#include "Scene/Scene.h"

#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Aurora
{

struct SceneAgentHooks
{
    std::function<bool(SceneNode& node, const std::filesystem::path& path, std::string& error)> onLoadCustomModel;
    std::function<void(std::string_view reason)> onSceneMutated;
    std::function<void(Scene& scene)> onSceneRestored;
};

class SceneAgentBridge
{
public:
    static constexpr std::size_t MaxHistoryDepth = 64;

    explicit SceneAgentBridge(Scene& scene, SceneAgentHooks hooks = {});
    ~SceneAgentBridge();

    SceneAgentBridge(const SceneAgentBridge&) = delete;
    SceneAgentBridge& operator=(const SceneAgentBridge&) = delete;

    void Attach(AgentServer& server);
    void Detach();

    bool Undo(std::string& error);
    bool Redo(std::string& error);
    std::size_t UndoDepth() const { return undoStack_.size(); }
    std::size_t RedoDepth() const { return redoStack_.size(); }

    nlohmann::json BuildInspectValue(AgentDetailLevel detail) const;

private:
    void PushUndoSnapshot(const nlohmann::json& snapshot);
    bool ApplyTransformPatch(SceneNode& node, const nlohmann::json& txJson, bool dryRun, std::string& error);
    bool ApplyComponentsPatch(SceneNode& node, const nlohmann::json& compsJson, bool createMissing,
        bool dryRun, std::string& error);
    bool ExecuteBatchOp(const nlohmann::json& op, std::unordered_map<std::string, NodeId>& refs,
        nlohmann::json& outOpResult, std::string& error);
    SceneNode* ResolveNodeOrRef(const nlohmann::json& token,
        const std::unordered_map<std::string, NodeId>& refs, std::string& error);
    void NotifyMutated(std::string_view reason);

    Scene& scene_;
    SceneAgentHooks hooks_;
    AgentServer* server_ = nullptr;
    std::vector<std::string> registeredCommands_;
    ScopedInspectNode inspectNode_;
    ScopedCheckpointProvider checkpointProvider_;

    std::deque<nlohmann::json> undoStack_;
    std::deque<nlohmann::json> redoStack_;
};

} // namespace Aurora
