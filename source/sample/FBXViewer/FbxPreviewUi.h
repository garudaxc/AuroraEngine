#pragma once

#include "FbxPreview.h"
#include "FbxPreviewRenderer.h"
#include "FbxPreviewSession.h"
#include "Render/Diagnostics/GizmoDraw.h"
#include "imgui.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace FbxViewer
{

bool PreviewFxaaEnabledAtStartup();
bool PreviewBloomEnabledAtStartup();

struct PreviewUiState
{
    bool normalMapsEnabled = true;
    bool showSkeleton = false;
    bool fitSkeleton = false;
    bool showNormals = false;
    bool showTangentSpace = false;
    bool uvView = false;
    bool animationTab = false;
    bool scrubbingAnimation = false;
    bool fitUv = true;
    std::array<double, 2> uvCenter{};
    double uvScale = 1.0;
    double uvFitScale = 1.0;
    ImVec2 uvCanvasSize{};
    std::unordered_map<std::uint32_t, std::size_t> uvChoices;
    bool resetTreeScroll = false;
    bool canOpenFile = true;
    bool collapsibleSidebar = true;
    bool sidebarCollapsed = false;
    std::array<float, 4> menuButtonRect{};
    std::vector<std::pair<std::string, std::filesystem::path>> sampleModels;
    std::string error;
    std::string checkerError;

    bool PointInMenuButton(float x, float y, float padding = 0.0f) const
    {
        return menuButtonRect[2] > menuButtonRect[0] && menuButtonRect[3] > menuButtonRect[1] &&
               x >= menuButtonRect[0] - padding && x <= menuButtonRect[2] + padding &&
               y >= menuButtonRect[1] - padding && y <= menuButtonRect[3] + padding;
    }
};

struct PreviewUiActions
{
    bool openDialog = false;
    bool endDrag = false;
    std::optional<WireframeMode> wireframe;
    std::optional<int> materialPreset;
    std::optional<std::filesystem::path> openSamplePath;
};

std::size_t ChosenUvIndex(const PreviewUiState& state, const SceneNode& node);

class PreviewUi
{
public:
    float DpiScale() const { return dpiScale_ > 0.0f ? dpiScale_ : 1.0f; }
    void Reset();
    void UpdateDisplayScale(float dpiScale);
    int SidebarWidth(Aurora::uint viewportWidth, float dpiScale, bool collapsed) const;

    PreviewUiActions DrawFrame(Aurora::uint width, Aurora::uint height, float dpiScale,
        PreviewSession& session, PreviewStyle& style, PreviewShaders& settings,
        const PreviewRenderer& renderer, bool& shadowsEnabled, PreviewUiState& state,
        int& outSidebar, Aurora::uint& outViewHeight);

    void DrawViewportOverlays(const PreviewModel& model, const PreviewSession& session,
        const PreviewDrawView& frame, const Aurora::Matrix4f& view,
        const Aurora::Vector3f& lightDirection, const Aurora::GizmoViewport& viewport,
        bool showSkeleton, float consoleHeight) const;

private:
    void DrawCollapsedToggle(PreviewUiState& state) const;
    void DrawInspector(int width, Aurora::uint height, PreviewSession& session, PreviewStyle& style,
        PreviewShaders& settings, const PreviewRenderer& renderer, bool& shadowsEnabled,
        PreviewUiState& state, PreviewUiActions& actions);
    void DrawInspectorHeader(PreviewSession& session, const PreviewRenderer& renderer,
        PreviewUiState& state, PreviewUiActions& actions) const;
    void DrawSceneTab(const PreviewModel* model, PreviewSession& session, const PreviewStyle& style,
        PreviewUiState& state) const;
    void DrawNodeProperties(const PreviewModel& model, std::size_t index, const PreviewStyle& style,
        PreviewUiState& state) const;
    void DrawNodeUv(const SceneNode& node, PreviewUiState& state) const;
    void DrawNodeMaterialsReadOnly(const PreviewModel& model, std::size_t index) const;
    void DrawRenderTab(PreviewSession& session, PreviewStyle& style, PreviewShaders& settings,
        const PreviewRenderer& renderer, bool& shadowsEnabled, PreviewUiState& state,
        PreviewUiActions& actions) const;
    void DrawAnimationTab(const PreviewModel* model, PreviewSession& session,
        const PreviewRenderer& renderer) const;
    void DrawPlaybackControls(int sidebar, Aurora::uint width, Aurora::uint top, Aurora::uint height,
        PreviewSession& session, PreviewUiState& state) const;
    void DrawUvView(int sidebar, Aurora::uint width, Aurora::uint height, const PreviewSession& session,
        PreviewUiState& state) const;
    void DrawUvCanvas(const UvSet& set, PreviewUiState& state) const;

    float dpiScale_ = 0.0f;
    float fontPixels_ = 0.0f;
    float fontCoverage_ = 0.0f;
};

} // namespace FbxViewer
