#pragma once

#include "FbxPreview.h"
#include "FbxPreviewRenderer.h"
#include "FbxPreviewSession.h"
#include "FbxPreviewUi.h"

#include "Core/CmdSystem.h"
#include "Render/Diagnostics/ConsoleOverlay.h"
#include "Render/Diagnostics/ProfilerOverlay.h"
#include "Render/Diagnostics/SceneInspectorUi.h"
#include "Scene/Scene.h"
#include "Scene/Agent/SceneAgentBridge.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace Aurora
{
class AgentServer;
}

namespace FbxViewer
{

struct ViewportRect
{
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    int Width() const { return right - left; }
    int Height() const { return bottom - top; }
    bool Empty() const { return right <= left || bottom <= top; }
    bool Contains(float x, float y) const
    {
        return x >= static_cast<float>(left) && x < static_cast<float>(right) &&
               y >= static_cast<float>(top) && y < static_cast<float>(bottom);
    }
};

class PreviewController
{
public:
    PreviewController();

    bool Initialize(bool interactive, PreviewStyle style, PreviewShaders shaders,
        std::optional<Scene> initialScene, std::filesystem::path initialPath, std::string& error);
    void Shutdown();

    void AttachAgent(Aurora::AgentServer& server);
    void DetachAgent();

    void QueueOpenModel(std::filesystem::path path);
    bool OpenModelNow(const std::filesystem::path& path);

    void Update(float seconds);
    PreviewUiActions Render(Aurora::uint width, Aurora::uint height, float dpiScale);

    void ApplyDrag(PreviewDrag mode, float dx, float dy, float dpiScale);
    void Zoom(float wheelSteps);
    void AlignView(PreviewAxis axis);
    void FitView();
    void ToggleWireframe();
    void ToggleSceneInspector() { showSceneInspector_ = !showSceneInspector_; }
    void SetWireframe(WireframeMode mode);
    void SetSurface(SurfaceMode mode);

    bool CanStartViewportInput() const;
    bool PointInViewport(float x, float y) const { return viewport_.Contains(x, y); }
    bool PointOverUiOverlay(float x, float y, float padding = 0.0f) const
    {
        return uiState_.PointInMenuButton(x, y, padding) ||
               profilerOverlay_.ContainsPoint(x, y, padding);
    }
    const ViewportRect& Viewport() const { return viewport_; }

    bool ShaderDrawFailed() const { return renderer_.ShaderDrawFailed(); }
    const PreviewStyle& Style() const { return style_; }
    Aurora::Scene& EngineScene() { return engineScene_; }
    const Aurora::Scene& EngineScene() const { return engineScene_; }
    PreviewSession& Session() { return session_; }
    const PreviewSession& Session() const { return session_; }
    PreviewRenderer& Renderer() { return renderer_; }
    const PreviewRenderer& Renderer() const { return renderer_; }
    PreviewUi& Ui() { return ui_; }
    PreviewUiState& UiState() { return uiState_; }
    const PreviewUiState& UiState() const { return uiState_; }
    PreviewShaders& Settings() { return settings_; }
    const PreviewShaders& Settings() const { return settings_; }
    Aurora::ConsoleOverlay& Console() { return console_; }
    const Aurora::ConsoleOverlay& Console() const { return console_; }

private:
    void BuildDefaultScene();
    void BindModelCallbacks();
    void PushControllerToScene(float aspect);
    void PullSceneToController();
    std::optional<std::size_t> SelectedNodeIndex(const PreviewModel& model) const;

    bool interactive_ = true;
    PreviewStyle style_{};
    WireframeMode previousWireframe_ = WireframeMode::Off;
    ViewportRect viewport_{};
    std::filesystem::path pendingPath_;
    std::optional<Scene> initialScene_;
    PreviewSession session_;
    PreviewRenderer renderer_;
    PreviewUi ui_;
    PreviewUiState uiState_;
    PreviewShaders settings_;
    bool shadowsEnabled_ = false;
    Aurora::ConsoleOverlay console_;
    Aurora::ProfilerOverlay profilerOverlay_;
    Aurora::SceneInspectorUi sceneInspector_;
    bool showSceneInspector_ = false;
    std::optional<Aurora::ConsoleCommand> modelCommand_;

    Aurora::Scene engineScene_;
    std::unique_ptr<Aurora::SceneAgentBridge> agentBridge_;
    std::uint64_t lastPulledRevision_ = 0;
    bool controllerDirty_ = true;
    bool agentMutatedScene_ = false;
};

} // namespace FbxViewer
