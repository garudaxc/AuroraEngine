#pragma once

#include "Core/AgentServer.h"
#include "Core/CheckpointRegistry.h"
#include "Core/InspectHub.h"
#include "Render/MeshGen/GlbExporter.h"
#include "Render/MeshGen/ProceduralMaterial.h"
#include "Scene/Scene.h"

#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Aurora
{
class SceneDiagnostics;

struct SceneAgentHooks
{
    std::function<bool(SceneNode& node, const std::filesystem::path& path, std::string& error)> onLoadCustomModel;
    std::function<bool(const MeshGen::ProceduralMaterialSet& materials,
        std::unordered_map<std::string, MeshGen::BakedMaterialImages>& outImages,
        std::string& error)> onBakeProceduralTextures;
    std::function<void(std::string_view reason)> onSceneMutated;
    std::function<void(Scene& scene)> onSceneRestored;
    std::function<bool(const nlohmann::json&, nlohmann::json&, std::string&)> onPreviewTexture;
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
    SceneDiagnostics& Diagnostics() { return *diagnostics_; }
    SceneDiagnostics* DiagnosticsPtr() { return diagnostics_.get(); }

    // Unified editing transaction helpers shared with SceneInspectorUi.
    nlohmann::json CaptureUndoState() const;
    void CommitExternalEdit(nlohmann::json&& beforeSnapshot, std::string_view reason);
    void NotifyExternalChange(std::string_view reason);

    bool Undo(std::string& error);
    bool Redo(std::string& error);
    std::size_t UndoDepth() const { return undoStack_.size(); }
    std::size_t RedoDepth() const { return redoStack_.size(); }

    nlohmann::json BuildInspectValue(AgentDetailLevel detail, std::string_view subPath = {}) const;

private:
    void RegisterProceduralCommands(AgentServer& server);
    nlohmann::json CaptureBeforeEdit(const nlohmann::json& edits) const;
    bool RestoreEdit(const nlohmann::json& snapshot, std::string& error);
    bool TransferHistory(std::deque<nlohmann::json>& from, std::deque<nlohmann::json>& to,
        std::string_view reason, std::string& error);
    void PushUndoSnapshot(nlohmann::json&& snapshot);
    static bool ApplyTransformPatch(SceneNode& node, const nlohmann::json& txJson, bool dryRun, std::string& error);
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
    std::unique_ptr<SceneDiagnostics> diagnostics_;
    std::vector<std::string> registeredCommands_;
    ScopedInspectNode inspectNode_;
    ScopedCheckpointProvider checkpointProvider_;
    bool installedRestoredCallback_ = false;

    std::deque<nlohmann::json> undoStack_;
    std::deque<nlohmann::json> redoStack_;
};

} // namespace Aurora
