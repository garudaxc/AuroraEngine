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
class PhysicsWorld;
class SceneDiagnostics;
class SceneRenderer;
class TerrainComponent;
struct TerrainCpuField;

struct SceneAgentHooks
{
    // Bind after setting host restoration logic. The renderer outlives the bridge.
    void BindRenderer(SceneRenderer& renderer);

    std::function<bool(SceneNode& node, const std::filesystem::path& path, std::string& error)> onLoadCustomModel;
    std::function<bool(const MeshGen::ProceduralMaterialSet& materials,
        std::unordered_map<std::string, MeshGen::BakedMaterialImages>& outImages,
        std::string& error)> onBakeProceduralTextures;
    std::function<void(std::string_view reason)> onSceneMutated;
    std::function<void(Scene& scene)> onSceneRestored;
    // Only full scene replacements restore the corresponding application session.
    std::function<nlohmann::json()> captureSession;
    std::function<void(const nlohmann::json&)> restoreSession;
    std::function<bool(const nlohmann::json&, nlohmann::json&, std::string&)> onPreviewTexture;
    std::function<bool(const nlohmann::json&, nlohmann::json&, std::string&)> onSurfaceTool;

    // Optional terrain & physics host hooks (CharacterSample / outdoor apps).
    // When omitted, TerrainPhysicsAgent falls back to on-demand CPU terrain & deterministic PhysicsWorld.
    std::function<std::shared_ptr<const TerrainCpuField>(NodeId nodeId)> onGetTerrainField;
    std::function<bool(bool syncAll, std::string& error)> onFlushTerrain;
    std::function<PhysicsWorld*()> onGetPhysicsWorld;
    std::function<bool(std::string& error)> onSyncPhysics;
    std::function<nlohmann::json()> onQueryCharacterPhysics;
    // Build a detached candidate first. Only publish after all synchronous work succeeds.
    using CommitTerrainEdit = std::function<void(NodeId, TerrainComponent&)>;
    std::function<bool(TerrainComponent&, const Vector3f&, std::shared_ptr<const TerrainCpuField>&,
        CommitTerrainEdit& commit, std::string& error)> onPrepareTerrainEdit;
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
    void ResetForNewScene();

    bool Undo(std::string& error);
    bool Redo(std::string& error);
    std::size_t UndoDepth() const { return undoStack_.size(); }
    std::size_t RedoDepth() const { return redoStack_.size(); }

    nlohmann::json BuildInspectValue(AgentDetailLevel detail, std::string_view subPath = {}) const;

private:
    struct TerrainPhysicsState;
    struct TerrainPhysicsStateDeleter
    {
        void operator()(TerrainPhysicsState* ptr) const noexcept;
    };

    void RegisterProceduralCommands(AgentServer& server);
    void RegisterTerrainAndPhysicsCommands(AgentServer& server);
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
    std::unique_ptr<TerrainPhysicsState, TerrainPhysicsStateDeleter> terrainPhysicsState_;
    std::vector<std::string> registeredCommands_;
    ScopedInspectNode inspectNode_;
    ScopedCheckpointProvider checkpointProvider_;
    bool installedRestoredCallback_ = false;

    std::deque<nlohmann::json> undoStack_;
    std::deque<nlohmann::json> redoStack_;
};

} // namespace Aurora
