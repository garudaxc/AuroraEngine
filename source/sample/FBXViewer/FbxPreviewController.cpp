#include "FbxPreviewController.h"

#include "Core/Profiler.h"
#include "Core/StartupProfiler.h"
#include "Render/GizmoDraw.h"
#include "Render/SceneDiagnostics.h"
#include "Render/Renderer.h"
#include "Scene/SceneComponents.h"
#include "imgui.h"
#include "imgui/imgui_internal.h"

#include <algorithm>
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
    BuildDefaultScene();
}

void PreviewController::BuildDefaultScene()
{
    engineScene_.Clear(false);

    Aurora::SceneNode& camNode = engineScene_.CreateNode("MainCamera", &engineScene_.Root(), SceneNodeFlags::Locked);
    auto& cam = camNode.AddComponent<CameraComponent>();
    cam.isPrimary_ = true;
    cam.fovDeg_ = 60.0f;
    cam.autoClipPlanes_ = true;
    cam.rigMode_ = CameraRigMode::Orbit;
    cam.clearColor_ = Vector4f(0.07f, 0.09f, 0.12f, 1.0f);

    Aurora::SceneNode& lightNode = engineScene_.CreateNode("KeyLight", &engineScene_.Root(), SceneNodeFlags::Locked);
    auto& light = lightNode.AddComponent<LightComponent>();
    light.lightType_ = LightType::Directional;
    light.priority_ = 100;
    light.color_ = Vector3f(settings_.lightColor.data());
    light.intensity_ = settings_.lightIntensity.value_or(2.2f);
    light.castShadows_ = shadowsEnabled_;
    std::string err;
    light.SetDirectionToLight(Vector3f(settings_.lightDirection.data()), err);

    Aurora::SceneNode& envNode = engineScene_.CreateNode("Environment", &engineScene_.Root(), SceneNodeFlags::Locked);
    auto& env = envNode.AddComponent<EnvironmentComponent>();
    env.mode_ = SceneEnvironmentMode::Studio;
    env.showSky_ = settings_.showSky;

    Aurora::SceneNode& ppNode = engineScene_.CreateNode("PostProcess", &engineScene_.Root(), SceneNodeFlags::Locked);
    auto& pp = ppNode.AddComponent<PostProcessComponent>();
    pp.exposureEv_ = settings_.exposureEv;
    pp.fxaaEnabled_ = settings_.fxaa;
    pp.bloom_ = settings_.bloom;
    pp.shadowMode_ = shadowsEnabled_ ? SceneShadowMode::ShadowMap : SceneShadowMode::Off;

    Aurora::SceneNode& modelNode = engineScene_.CreateNode("Model", &engineScene_.Root(), SceneNodeFlags::Locked);
    auto& model = modelNode.AddComponent<ModelComponent>();
    model.source_ = ModelSource::External;
    model.externalKey_ = "fbx_primary";
    BindModelCallbacks();
}

void PreviewController::BindModelCallbacks()
{
    if (Aurora::SceneNode* n = engineScene_.FindByPath("/Model"))
    {
        if (auto* m = n->GetComponent<ModelComponent>())
        {
            m->onLoadAsset = [this](ModelComponent&, const std::string& path, std::string& error) {
                const bool ok = OpenModelNow(std::filesystem::u8path(path));
                if (!ok)
                    error = uiState_.error;
                return ok;
            };
        }
    }
}

void PreviewController::AttachAgent(AgentServer& server)
{
    SceneAgentHooks hooks;
    hooks.onLoadCustomModel = [this](Aurora::SceneNode&, const std::filesystem::path& path, std::string& error) {
        if (!OpenModelNow(path))
        {
            error = uiState_.error;
            return false;
        }
        return true;
    };
    hooks.onSceneMutated = [this](std::string_view) {
        agentMutatedScene_ = true;
    };
    hooks.onSceneRestored = [this](Aurora::Scene&) {
        BindModelCallbacks();
        agentMutatedScene_ = true;
    };
    hooks.onSurfaceTool = [this](const nlohmann::json& request, nlohmann::json& result, std::string& error) {
        return renderer_.DynamicRenderer().SurfaceTool(request, result, error);
    };
    hooks.onPreviewTexture = [this](const nlohmann::json& request, nlohmann::json& result, std::string& error) {
        return renderer_.DynamicRenderer().PreviewTexture(request, result, error);
    };
    hooks.onBakeProceduralTextures = [this](const Aurora::MeshGen::ProceduralMaterialSet& mats,
        std::unordered_map<std::string, Aurora::MeshGen::BakedMaterialImages>& outImages,
        std::string& error) {
        return renderer_.DynamicRenderer().BakeProceduralMaterialImages(mats, outImages, error);
    };
    agentBridge_ = std::make_unique<SceneAgentBridge>(engineScene_, std::move(hooks));
    agentBridge_->Attach(server);
}

void PreviewController::DetachAgent()
{
    agentBridge_.reset();
}

void PreviewController::PushControllerToScene(float aspect)
{
    if (auto* cam = engineScene_.FindPrimaryCamera())
    {
        const auto& orbit = session_.orbit;
        const float fovRad = cam->GetFovRadians();
        const float dist = orbit.Distance(fovRad, aspect);
        const Vector3f eye = orbit.Eye(dist);
        const bool useOrbitUp = orbit.axis || std::abs(orbit.elevation) > Mathf::HALF_PI - 0.01f;
        const Vector3f up = useOrbitUp ? orbit.Axes().up : Vector3f::UNIT_Z;
        const Matrix4f view = Matrix4f::LookAtRH(eye, orbit.target, up);

        const auto* model = session_.Model();
        const auto world = PreviewModelMatrix(session_.modelRotation);
        const auto bounds = model ? TransformPreviewBounds(model->displayBounds, world) : AABB{};
        const auto clip = model ? PreviewClipPlanes(bounds, view, dist) : Vector2f{0.1f, 100.0f};
        cam->nearPlane_ = clip.x;
        cam->farPlane_ = clip.y;
        cam->orbitTarget_ = cam->orbitGoalTarget_ = orbit.target;
        cam->orbitDistance_ = cam->orbitTargetDistance_ = dist;
        if (Aurora::SceneNode* camNode = cam->Owner())
        {
            Transform tx;
            tx.LookAt(eye, orbit.target, up);
            camNode->SetLocalTransform(tx);
        }
        if (dist < cam->minDistance_)
            cam->minDistance_ = std::clamp(dist, 0.01f, 100.0f);
        if (dist > cam->maxDistance_)
            cam->maxDistance_ = std::clamp(dist, 0.1f, 10000.0f);
        cam->SyncRigFromNode();
    }

    if (Aurora::SceneNode* lightNode = engineScene_.FindByPath("/KeyLight"))
    {
        if (auto* light = lightNode->GetComponent<LightComponent>())
        {
            light->color_ = Vector3f(settings_.lightColor.data());
            if (settings_.lightIntensity)
                light->intensity_ = *settings_.lightIntensity;
            light->castShadows_ = shadowsEnabled_;
            std::string err;
            light->SetDirectionToLight(Vector3f(settings_.lightDirection.data()), err);
        }
    }

    if (auto* env = engineScene_.FindFirstComponent<EnvironmentComponent>(false))
        env->showSky_ = settings_.showSky;

    if (auto* pp = engineScene_.FindFirstComponent<PostProcessComponent>(false))
    {
        pp->exposureEv_ = settings_.exposureEv;
        pp->fxaaEnabled_ = settings_.fxaa;
        pp->bloom_ = settings_.bloom;
        pp->shadowMode_ = shadowsEnabled_ ? SceneShadowMode::ShadowMap : SceneShadowMode::Off;
    }

    if (Aurora::SceneNode* modelNode = engineScene_.FindByPath("/Model"))
    {
        modelNode->SetLocalRotation(session_.modelRotation);
        if (auto* m = modelNode->GetComponent<ModelComponent>())
        {
            m->surfaceMode_ = static_cast<ModelSurfaceMode>(style_.surface);
            m->wireframeMode_ = static_cast<ModelWireframeMode>(style_.wireframe);
            if (const auto* pm = session_.Model())
            {
                m->assetPath_ = pm->path.u8string();
                m->SetStats(pm->displayBounds, pm->scene.vertices.size(), pm->scene.indices.size() / 3,
                    pm->scene.ranges.size(), pm->scene.materials.size(), !pm->skeleton.empty());
            }
        }
    }
    lastPulledRevision_ = engineScene_.Revision();
}

void PreviewController::PullSceneToController()
{
    if (Aurora::SceneNode* lightNode = engineScene_.FindByPath("/KeyLight"))
    {
        if (const auto* light = lightNode->GetComponent<LightComponent>())
        {
            settings_.lightColor = {light->color_.x, light->color_.y, light->color_.z};
            settings_.lightIntensity = light->intensity_;
            const Vector3f d = light->DirectionToLight();
            settings_.lightDirection = {d.x, d.y, d.z};
            shadowsEnabled_ = light->castShadows_;
        }
    }
    if (const auto* env = engineScene_.FindFirstComponent<EnvironmentComponent>(false))
        settings_.showSky = env->showSky_;
    if (const auto* pp = engineScene_.FindFirstComponent<PostProcessComponent>(false))
    {
        settings_.exposureEv = pp->exposureEv_;
        settings_.fxaa = pp->fxaaEnabled_;
        settings_.bloom = pp->bloom_;
        shadowsEnabled_ = pp->shadowMode_ != SceneShadowMode::Off && shadowsEnabled_;
    }
    if (Aurora::SceneNode* modelNode = engineScene_.FindByPath("/Model"))
    {
        session_.modelRotation = modelNode->LocalTransform().GetRotation();
        if (const auto* m = modelNode->GetComponent<ModelComponent>())
        {
            style_.surface = static_cast<SurfaceMode>(m->surfaceMode_);
            style_.wireframe = static_cast<WireframeMode>(m->wireframeMode_);
        }
    }
    agentMutatedScene_ = false;
    lastPulledRevision_ = engineScene_.Revision();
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

    PushControllerToScene(16.0f / 9.0f);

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
    DetachAgent();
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
    controllerDirty_ = true;
    PushControllerToScene(viewport_.Empty() ? (16.0f / 9.0f)
        : (static_cast<float>(viewport_.Width()) / static_cast<float>(viewport_.Height())));
    return true;
}

void PreviewController::Update(float seconds)
{
    GA_PROFILE_SCOPE_CAT("PreviewController::Update", ProfileCategory::Update);
    if (!pendingPath_.empty())
        OpenModelNow(std::exchange(pendingPath_, {}));
    if (agentMutatedScene_ || engineScene_.Revision() != lastPulledRevision_)
        PullSceneToController();
    session_.UpdateAnimation(uiState_.scrubbingAnimation ? 0.0 : seconds);
    session_.UpdateTextureRoutes();
}

PreviewUiActions PreviewController::Render(uint width, uint height, float dpiScale)
{
    PreviewUiActions actions;
    int sidebar = 0;
    uint viewHeight = height;
    float consoleHeight = 0.0f;

    if (agentMutatedScene_ || engineScene_.Revision() != lastPulledRevision_)
        PullSceneToController();

    if (interactive_)
    {
        const auto prevStyle = style_;
        const auto prevSettings = settings_;
        const bool prevShadows = shadowsEnabled_;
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
            if (showSceneInspector_)
                sceneInspector_.DrawWindow("Scene Inspector", engineScene_, agentBridge_.get(), &showSceneInspector_);
        }
        if (actions.wireframe)
            SetWireframe(*actions.wireframe);
        if (actions.materialPreset)
            renderer_.SelectMaterialPreset(*actions.materialPreset, session_.VertexFactory(), uiState_.error);
        if (actions.openSamplePath)
            QueueOpenModel(std::move(*actions.openSamplePath));
        const bool uiEdited =
            style_.surface != prevStyle.surface ||
            style_.wireframe != prevStyle.wireframe ||
            settings_.showSky != prevSettings.showSky ||
            settings_.fxaa != prevSettings.fxaa ||
            settings_.exposureEv != prevSettings.exposureEv ||
            settings_.lightColor != prevSettings.lightColor ||
            settings_.lightDirection != prevSettings.lightDirection ||
            settings_.lightIntensity != prevSettings.lightIntensity ||
            shadowsEnabled_ != prevShadows ||
            settings_.bloom.enabled != prevSettings.bloom.enabled ||
            settings_.bloom.threshold != prevSettings.bloom.threshold ||
            settings_.bloom.intensity != prevSettings.bloom.intensity ||
            settings_.bloom.scatter != prevSettings.bloom.scatter;
        if (uiEdited)
        {
            controllerDirty_ = true;
            const float aspect = viewHeight > 0
                ? (static_cast<float>((std::max)(1, static_cast<int>(width) - sidebar)) / static_cast<float>(viewHeight))
                : (16.0f / 9.0f);
            PushControllerToScene(aspect);
        }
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

    const float aspect = static_cast<float>(width - sidebar) / static_cast<float>(viewHeight);
    if (controllerDirty_ && !agentMutatedScene_)
    {
        PushControllerToScene(aspect);
        controllerDirty_ = false;
    }

    ExtractedRenderScene extracted = ExtractRenderScene(engineScene_, aspect);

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
    ScopedSceneCounters counters(agentBridge_ != nullptr);
    const auto result = renderer_.RenderFrame(session_, extracted, request, uiState_.error);
    if (agentBridge_ && result.rendered)
    {
        SceneFrameInfo info;
        info.surfaceStats = renderer_.DynamicRenderer().SurfaceStats();
        info.left = static_cast<int>(sidebar);
        info.width = static_cast<int>(width - sidebar);
        info.height = static_cast<int>(viewHeight);
        info.hdr = result.hdr;
        info.hdrAvailable = renderer_.HasHdrScene();
        info.shadowMap = result.shadowMap;
        info.dynamicReceivesShadow = false;
        info.infiniteGroundLightSlots = 0;
        info.gpuDriven = renderer_.DynamicRenderer().GpuDriven().GetLastFrameStats();
        info.spatialIndex = extracted.spatialStats;
        if (const Aurora::SceneNode* modelNode = engineScene_.FindByPath("/Model"))
        {
            ExternalNodeRenderState ext;
            ext.nodeId = modelNode->Id();
            ext.pathType = "fbx_preview";
            ext.ready = model != nullptr;
            ext.draws = result.modelDraws;
            ext.castsShadow = ext.ready && info.shadowMap;
            ext.receivesShadow = ext.castsShadow;
            ext.worldBounds = result.drawView.bounds;
            info.externalNodes.push_back(ext);
        }
        agentBridge_->Diagnostics().Publish(extracted, info, counters);
    }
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
    const float fovRad = engineScene_.FindPrimaryCamera()
        ? engineScene_.FindPrimaryCamera()->GetFovRadians()
        : (Mathf::PI / 3.0f);
    ApplyPreviewDrag(mode, dx, dy, effectiveScale, fovRad,
        static_cast<float>(viewport_.Width()), static_cast<float>(viewport_.Height()),
        session_.orbit, session_.modelRotation, settings_.lightDirection);
    controllerDirty_ = true;
}

void PreviewController::Zoom(float wheelSteps)
{
    session_.orbit.ZoomBy(wheelSteps);
    controllerDirty_ = true;
}

void PreviewController::AlignView(PreviewAxis axis)
{
    session_.AlignView(axis);
    uiState_.fitSkeleton = uiState_.showSkeleton;
    controllerDirty_ = true;
}

void PreviewController::FitView()
{
    session_.orbit.Fit();
    uiState_.fitSkeleton = uiState_.showSkeleton;
    controllerDirty_ = true;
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
    if (Aurora::SceneNode* modelNode = engineScene_.FindByPath("/Model"))
    {
        if (auto* m = modelNode->GetComponent<ModelComponent>())
            m->wireframeMode_ = static_cast<ModelWireframeMode>(mode);
    }
    engineScene_.BumpRevision("preview.wireframe");
    lastPulledRevision_ = engineScene_.Revision();
}

void PreviewController::SetSurface(SurfaceMode mode)
{
    style_.surface = mode;
    if (Aurora::SceneNode* modelNode = engineScene_.FindByPath("/Model"))
    {
        if (auto* m = modelNode->GetComponent<ModelComponent>())
            m->surfaceMode_ = static_cast<ModelSurfaceMode>(mode);
    }
    engineScene_.BumpRevision("preview.surface");
    lastPulledRevision_ = engineScene_.Revision();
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
