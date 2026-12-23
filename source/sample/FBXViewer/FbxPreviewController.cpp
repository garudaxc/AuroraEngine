#include "FbxPreviewController.h"

#include "Core/Profiler.h"
#include "Core/StartupProfiler.h"
#include "Render/GizmoDraw.h"
#include "Render/Renderer.h"
#include "imgui.h"
#include "imgui/imgui_internal.h"

#include <iostream>
#include <utility>

namespace FbxViewer
{

using namespace Aurora;

PreviewController::PreviewController()
    : session_(true)
{
    settings_.fxaa = PreviewFxaaEnabledAtStartup();
    settings_.bloom.enabled = PreviewBloomEnabledAtStartup();
}

bool PreviewController::Initialize(bool interactive, PreviewStyle style, PreviewShaders shaders,
    std::optional<Scene> initialScene, std::filesystem::path initialPath, std::string& error)
{
    interactive_ = interactive;
    style_ = style;
    settings_ = std::move(shaders);
    settings_.fxaa = PreviewFxaaEnabledAtStartup();
    settings_.bloom.enabled = settings_.bloomOverride.value_or(PreviewBloomEnabledAtStartup());
    initialScene_ = std::move(initialScene);
    pendingPath_ = std::move(initialPath);

    shadowsEnabled_ = settings_.ShadowsEnabled(interactive_);
    if (!renderer_.Initialize(settings_, style_, interactive_, session_.VertexFactory(), uiState_.error))
    {
        error = uiState_.error;
        return false;
    }

    for (const auto& preset : settings_.texturePresets)
    {
        if (!session_.LoadRoutePreset(preset, uiState_.error))
        {
            error = uiState_.error;
            std::cerr << "error: " << uiState_.error << '\n';
            return false;
        }
    }
    if (!interactive_ && !settings_.texturePresets.empty() &&
        (style_.surface != SurfaceMode::Material || !renderer_.SupportsRoutedTextures()))
    {
        error = "--texture-preset requires --mode material and the routed PBR Shader";
        std::cerr << "error: " << error << '\n';
        return false;
    }

    if (initialScene_)
    {
        bool replaced = false;
        {
            GA_STARTUP_SCOPE("fbx.upload_model", "asset");
            replaced = session_.ReplaceModel(pendingPath_, std::move(*initialScene_), uiState_.error);
        }
        if (!replaced)
        {
            error = uiState_.error;
            std::cerr << "error: " << uiState_.error << '\n';
            return false;
        }
        if (const auto* model = session_.Model())
        {
            StartupProfiler::Get().SetMetadata("triangle_count", model->scene.indices.size() / 3);
            StartupProfiler::Get().SetMetadata("vertex_count", model->scene.vertices.size());
            StartupProfiler::Get().SetMetadata("material_count", model->scene.materials.size());
        }
        initialScene_.reset();
        pendingPath_.clear();
    }

    if (interactive_)
    {
        modelCommand_.emplace(GetCommandSystem().RegisterCommand("fbxviewer.model",
            "fbxviewer.model - Show the loaded model path and node count.",
            [this](const Arguments& args) -> CommandResult {
                if (args.NumArgs() != 1)
                    return {false, {"Usage: fbxviewer.model"}};
                const auto* model = session_.Model();
                if (!model)
                    return {true, {"No FBX model loaded."}};
                return {true, {model->path.u8string(), "Nodes: " + std::to_string(model->scene.nodes.size())}};
            }));
    }

    return true;
}

void PreviewController::Shutdown()
{
    modelCommand_.reset();
    session_.Clear();
    renderer_.Shutdown();
    ui_.Reset();
}

void PreviewController::QueueOpenModel(std::filesystem::path path)
{
    pendingPath_ = std::move(path);
}

bool PreviewController::OpenModelNow(const std::filesystem::path& path)
{
    if (!session_.OpenModel(path, uiState_.error))
    {
        uiState_.error = path.filename().u8string() + ": " + uiState_.error;
        return false;
    }

    uiState_.resetTreeScroll = true;
    style_ = {};
    previousWireframe_ = WireframeMode::Off;
    uiState_.uvView = false;
    uiState_.uvChoices.clear();
    uiState_.fitUv = true;
    uiState_.fitSkeleton = uiState_.showSkeleton;
    uiState_.checkerError.clear();
    renderer_.ResetModelState();
    return true;
}

void PreviewController::Update(float seconds)
{
    GA_PROFILE_SCOPE_CAT("PreviewController::Update", ProfileCategory::Update);
    if (!pendingPath_.empty())
        OpenModelNow(std::exchange(pendingPath_, {}));
    session_.UpdateAnimation(uiState_.scrubbingAnimation ? 0.0 : seconds);
    session_.UpdateTextureRoutes();
}

PreviewUiActions PreviewController::Render(uint width, uint height, float dpiScale)
{
    PreviewUiActions actions;
    int sidebar = 0;
    uint viewHeight = height;
    float consoleHeight = 0.0f;

    if (interactive_)
    {
        {
            GA_PROFILE_SCOPE_CAT("PreviewUi::DrawFrame", ProfileCategory::UI);
            actions = ui_.DrawFrame(width, height, dpiScale, session_, style_, settings_, renderer_,
                shadowsEnabled_, uiState_, sidebar, viewHeight);
            consoleHeight = console_.Draw();
            const float overlayY = consoleHeight;
            const float overlayH = static_cast<float>(viewHeight) > consoleHeight
                ? static_cast<float>(viewHeight) - consoleHeight : 0.0f;
            profilerOverlay_.Draw({
                static_cast<float>(sidebar),
                overlayY,
                static_cast<float>(width > static_cast<uint>(sidebar) ? width - static_cast<uint>(sidebar) : 0),
                overlayH,
                ui_.DpiScale()
            });
        }
        if (actions.wireframe)
            SetWireframe(*actions.wireframe);
        if (actions.materialPreset)
            renderer_.SelectMaterialPreset(*actions.materialPreset, session_.VertexFactory(), uiState_.error);
        if (actions.openSamplePath)
            QueueOpenModel(std::move(*actions.openSamplePath));
    }

    viewport_ = {sidebar, 0, static_cast<int>(width), static_cast<int>(viewHeight)};
    const Color clearColor(0.07f, 0.09f, 0.12f, 1.0f);
    GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, clearColor);
    const auto* model = session_.Model();
    if (uiState_.uvView || viewport_.Empty())
        return actions;

    if (model && style_.surface == SurfaceMode::Checker && style_.wireframe != WireframeMode::Only)
    {
        const auto node = SelectedNodeIndex(*model);
        const auto set = node ? ChosenUvIndex(uiState_, model->scene.nodes[*node]) : 0;
        if (!session_.SetCheckerUv(node, set, uiState_.checkerError))
            style_.surface = SurfaceMode::Solid;
    }

    const auto selectedNode = model ? SelectedNodeIndex(*model) : std::nullopt;
    const std::size_t selectedUv = (model && selectedNode)
        ? ChosenUvIndex(uiState_, model->scene.nodes[*selectedNode]) : 0;
    const bool fitSkeleton = std::exchange(uiState_.fitSkeleton, false);

    const PreviewRenderRequest request{
        sidebar,
        width,
        height,
        viewHeight,
        clearColor,
        style_,
        settings_,
        interactive_,
        shadowsEnabled_,
        uiState_.normalMapsEnabled,
        uiState_.showSkeleton,
        fitSkeleton,
        uiState_.showNormals,
        uiState_.showTangentSpace,
        selectedNode,
        selectedUv,
    };
    const auto result = renderer_.RenderFrame(session_, camera_, request, uiState_.error);
    if (interactive_ && model && result.rendered)
    {
        const GizmoViewport viewport{static_cast<float>(sidebar), 0,
            static_cast<float>(width - sidebar), static_cast<float>(viewHeight), ui_.DpiScale()};
        const bool showSkeleton = uiState_.showSkeleton && !model->skeleton.empty();
        ui_.DrawViewportOverlays(*model, session_, result.drawView, result.view,
            Vector3f(settings_.lightDirection.data()), viewport, showSkeleton, consoleHeight);
    }

    return actions;
}

void PreviewController::ApplyDrag(PreviewDrag mode, float dx, float dy, float dpiScale)
{
    if (viewport_.Empty())
        return;
    const float effectiveScale = dpiScale > 0.0f ? dpiScale : ui_.DpiScale();
    ApplyPreviewDrag(mode, dx, dy, effectiveScale, camera_.GetFov(),
        static_cast<float>(viewport_.Width()), static_cast<float>(viewport_.Height()),
        session_.orbit, session_.modelRotation, settings_.lightDirection);
}

void PreviewController::Zoom(float wheelSteps)
{
    session_.orbit.ZoomBy(wheelSteps);
}

void PreviewController::AlignView(PreviewAxis axis)
{
    session_.AlignView(axis);
    uiState_.fitSkeleton = uiState_.showSkeleton;
}

void PreviewController::FitView()
{
    session_.orbit.Fit();
    uiState_.fitSkeleton = uiState_.showSkeleton;
}

void PreviewController::ToggleWireframe()
{
    if (!renderer_.SupportsWireframe())
        return;
    SetWireframe(style_.wireframe == WireframeMode::Only ? previousWireframe_ : WireframeMode::Only);
}

void PreviewController::SetWireframe(WireframeMode mode)
{
    if (!renderer_.SupportsWireframe() && mode != WireframeMode::Off)
        return;
    if (mode != WireframeMode::Only)
        previousWireframe_ = mode;
    style_.wireframe = mode;
}

void PreviewController::SetSurface(SurfaceMode mode)
{
    style_.surface = mode;
}

bool PreviewController::CanStartViewportInput() const
{
    const auto* gui = ImGui::GetCurrentContext();
    return !uiState_.uvView && session_.Model() && gui && !ImGui::IsAnyItemActive() &&
        gui->OpenPopupStack.empty();
}

std::optional<std::size_t> PreviewController::SelectedNodeIndex(const PreviewModel& model) const
{
    if (session_.selectedNode)
        return model.nodeIndices.at(*session_.selectedNode);
    return {};
}

} // namespace FbxViewer
