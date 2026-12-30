#include "Physics/CharacterController.h"
#include "CharacterLocomotion.h"
#include "DemoSession.h"
#include "InspectionSession.h"
#include "NightLighting.h"

#include "Core/AgentServer.h"
#if defined(_WIN32)
#include "Core/Application.h"
#include "Core/CVarConfig.h"
#include "MobilePreview.h"
#include "PlatformWin.h"
#include "RenderDocWin.h"
#else
#include "MobileCharacterSample.h"
#include "MobileControls.h"
#endif
#include "Core/CheckpointRegistry.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/Reflection.h"
#include "Core/SimulationControl.h"
#include "Physics/CameraCollision.h"
#include "Physics/PhysicsWorld.h"
#include "Render/Diagnostics/SceneDiagnostics.h"
#include "Render/RHI/FrameReadback.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/RHI/Gui.h"
#include "Render/Diagnostics/ProfilerOverlay.h"
#include "Render/Diagnostics/RenderVisualization.h"
#include "Render/Pipeline/SceneDynamicRenderer.h"
#include "Render/Diagnostics/SceneInspectorUi.h"
#include "Render/Particles/SceneParticlePass.h"
#include "Render/Pipeline/SceneRenderer.h"
#include "Render/Characters/SkinnedModel.h"
#include "Scene/SceneRuntime.h"
#include "Scene/Procedural/SceneGeneration.h"
#include "Render/TextureGen/TextureGraph.h"
#include "Resource/AssetCatalog.h"
#include "Resource/FbxAnimationLoader.h"
#include "Resource/GltfSceneLoader.h"
#include "Scene/InputState.h"
#include "Scene/Scene.h"
#include "Scene/Agent/SceneAgentBridge.h"
#include "Scene/SceneComponents.h"
#include "Scene/TerrainComponent.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderPackPaths.h"
#include "System/Platform.h"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
using namespace Aurora;
using namespace CharacterSample;
namespace fs = std::filesystem;

constexpr float FixedDt = 1.0f / 60.0f;

class CharacterControllerComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc()
    {
        static const TypeDesc desc = TypeBuilder<CharacterControllerComponent>(
            "CharacterController", "Third-person character physics, locomotion state, and speeds")
            .Field("enabled", &CharacterControllerComponent::enabled_).Summary().Default(true)
            .Field("position", &CharacterControllerComponent::position_).Summary().Unit("meters")
                .OnChanged([](CharacterControllerComponent& c) { c.positionDirty_ = true; })
            .Field("velocity", &CharacterControllerComponent::velocity_).ReadOnly().Unit("m/s")
            .Field("horizontal_speed", &CharacterControllerComponent::horizontalSpeed_).Summary().ReadOnly().Unit("m/s")
            .Field("facing_yaw", &CharacterControllerComponent::facingYaw_).Summary().Unit("radians")
                .OnChanged([](CharacterControllerComponent& c) { c.positionDirty_ = true; })
            .Field("grounded", &CharacterControllerComponent::grounded_).Summary().ReadOnly()
            .Field("ground_normal", &CharacterControllerComponent::groundNormal_).ReadOnly()
            .Field("slope_angle_deg", &CharacterControllerComponent::slopeAngleDeg_).Summary().ReadOnly().Unit("degrees")
            .Field("sliding", &CharacterControllerComponent::sliding_).Summary().ReadOnly()
            .Field("locomotion_state", &CharacterControllerComponent::locomotionState_).Summary().ReadOnly()
            .Field("walk_speed", &CharacterControllerComponent::walkSpeed_).Range(1.0, 6.0).Unit("m/s").Default(2.2f)
            .Field("run_speed", &CharacterControllerComponent::runSpeed_).Range(3.0, 12.0).Unit("m/s").Default(5.6f)
            .Field("jump_speed", &CharacterControllerComponent::jumpSpeed_).Range(2.0, 12.0).Unit("m/s").Default(6.2f)
            .Field("capsule_radius", &CharacterControllerComponent::capsuleRadius_).Range(0.1, 1.5).Unit("meters").Default(0.32f)
            .Field("capsule_height", &CharacterControllerComponent::capsuleHeight_).Range(0.5, 3.5).Unit("meters").Default(1.75f)
            .Field("max_slope_deg", &CharacterControllerComponent::maxSlopeDeg_).Range(10.0, 80.0).Unit("degrees").Default(45.0f)
            .Field("max_step_height", &CharacterControllerComponent::maxStepHeight_).Range(0.0, 1.0).Unit("meters").Default(0.40f)
            .Field("stick_to_floor_step_down", &CharacterControllerComponent::stickToFloorStepDown_).Range(0.0, 1.5).Unit("meters").Default(0.50f)
            .Field("target_anchor_height", &CharacterControllerComponent::targetAnchorHeight_).Range(0.4, 2.5).Unit("meters").Default(1.25f)
            .Field("mouse_sensitivity", &CharacterControllerComponent::mouseSensitivity_).Range(0.0005, 0.02).Default(0.0028f)
            .Action("reset", "Reset character controller, locomotion, and camera to origin.",
                R"({"properties":{},"type":"object"})"_schema,
                AgentPermission::RuntimeMutate,
                [](CharacterControllerComponent& c, const nlohmann::json&, bool& ok, std::string&) -> nlohmann::json {
                    c.resetRequested_ = true;
                    if (c.onReset)
                        c.onReset();
                    ok = true;
                    return c.Serialize(AgentDetailLevel::Summary);
                })
            .Build();
        return desc;
    }

    std::unique_ptr<SceneComponent> Clone() const override
    {
        auto copy = std::make_unique<CharacterControllerComponent>(*this);
        copy->onReset = {};
        return copy;
    }

    Vector3f position_ = Vector3f::ZERO;
    Vector3f velocity_ = Vector3f::ZERO;
    float horizontalSpeed_ = 0.0f;
    float facingYaw_ = -Mathf::HALF_PI;
    bool grounded_ = true;
    Vector3f groundNormal_ = Vector3f::UNIT_Z;
    float slopeAngleDeg_ = 0.0f;
    bool sliding_ = false;
    std::string locomotionState_ = "Idle";
    float walkSpeed_ = 2.2f;
    float runSpeed_ = 5.6f;
    float jumpSpeed_ = 6.2f;
    float capsuleRadius_ = 0.32f;
    float capsuleHeight_ = 1.75f;
    float maxSlopeDeg_ = 45.0f;
    float maxStepHeight_ = 0.40f;
    float stickToFloorStepDown_ = 0.50f;
    float targetAnchorHeight_ = 1.25f;
    float mouseSensitivity_ = 0.0028f;

    bool positionDirty_ = false;
    bool resetRequested_ = false;
    std::function<void()> onReset;
};

struct Options
{
    RendererType renderer = IRenderDevice::GetDefaultType();
    bool smoke = false;
    unsigned width = 1280;
    unsigned height = 720;
    fs::path assetsDir;
    fs::path modelPath;
    fs::path animDir;
    fs::path pngPath;
    fs::path scenePath;
    std::string previewPose;
    std::string terrainPreset;
    std::string demo;
    std::optional<RenderVisualizationMode> vizOverride;
    std::optional<bool> rtaoOverride;
    std::optional<SceneShadowMode> shadowOverride;
    std::wstring agentPipe;
    std::vector<fs::path> assetLibraries;
    bool headless = false;
    bool noVSync = false;
    bool agentReadOnly = false;
    bool renderDoc = false;
    std::optional<unsigned> initialView;
    std::optional<std::array<float, 7>> initialCamera;
    nlohmann::json publication = nlohmann::json::object();

    bool Offscreen() const { return smoke || !pngPath.empty() || !previewPose.empty(); }
    const char* BackendName() const { return renderer == RendererType::Vulkan ? "vulkan" : "dx11"; }
};

std::string LowerExt(const fs::path& p)
{
    std::string ext = p.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

fs::path ResolveFirstExisting(std::initializer_list<fs::path> candidates)
{
    std::error_code ec;
    for (const auto& c : candidates)
    {
        if (!c.empty() && fs::exists(c, ec))
            return c;
    }
    return {};
}

class CharacterGame
{
public:
    explicit CharacterGame(const Options& options) : options_(options)
    {
        RegisterSceneComponent<CharacterControllerComponent>();
        BuildDefaultScene();
    }

#if defined(_WIN32)
    void ConfigureStartup()
    {
        if (IsMobileRender())
            GetCommandSystem().SetCVarText("r.Vulkan.RayTracing", "false", CVarSource::Code);
        if (options_.noVSync)
            GetCommandSystem().SetCVarText("r.Present.VSync", "false", CVarSource::CommandLine);
        if (std::getenv("GA_TEST_VK_VALIDATION"))
            GetCommandSystem().SetCVarText("r.Vulkan.ValidationLayer", "true", CVarSource::Code);
    }

#endif
    bool Initialize()
    {
        try
        {
            std::string error;
#if defined(_WIN32)
            const fs::path exeDir = GetExecutableDirectory();
            const bool vk = options_.renderer == RendererType::Vulkan;

            if (IsMobileRender())
            {
                assets_ = OpenShaderAssets(exeDir / "mobile/fbxviewer.vulkan", {}, error);
                GLog->Info("Mobile Preview: %s", options_.publication.dump().c_str());
            }
            else
            {
                const auto packPath = FindShaderPack(exeDir, "fbxviewer", vk);
                const fs::path shaderRoot = packPath.empty()
                    ? ResolveFirstExisting({
                        vk ? (exeDir / "fbxviewer.vulkan") : fs::path{},
                        fs::current_path() / "dev/data/shader/dx11",
                        exeDir / "../../dev/data/shader/dx11",
                    })
                    : fs::path{};
                assets_ = OpenShaderAssets(shaderRoot, packPath, error);
                options_.assetsDir = exeDir / "assets";
            }
#else
            assets_ = OpenShaderAssets("fbxviewer.vulkan", {}, error);
#endif
            if (!assets_)
                return Fail(error.empty() ? "Could not open shader assets." : error);

            demoDir_ = options_.assetsDir / "demos";
            RendererConfig config;
            config.particleDensity = demoDir_ / "clouds.json";
            config.effectDirectory = demoDir_;
            config.oceanDetail = demoDir_ / "ocean-detail.ktx2";
            if (IsMobileRender()) config.surfaceLibrary = options_.assetsDir;
            config.onTerrainPrepared = [this](std::string& err) { return runtime_.SyncPhysics(err); };
            if (!renderer_.Initialize(*assets_, scene_, error, config) ||
                !LoadCharacterAndAnimations(error) || !renderer_.PrepareSkin(model_, error))
                return Fail(error);

            auto& pp = PostProcessComp();
            if (options_.vizOverride)
            {
                pp.visualizationMode_ = *options_.vizOverride;
                SetRenderVisualizationCVar(pp.visualizationMode_);
            }
            if (options_.rtaoOverride)
                pp.rtao_.enabled = *options_.rtaoOverride;

            const bool rtAvailable = renderer_.RayTracingReady();
            if (options_.shadowOverride)
                pp.shadowMode_ = *options_.shadowOverride;
            else
                pp.shadowMode_ = rtAvailable ? SceneShadowMode::RayTraced : SceneShadowMode::ShadowMap;

#if defined(_WIN32)
            if (!IsMobileRender()) TryInitProceduralGround(exeDir);
            if (options_.Offscreen() && DemoSession::Find(options_.demo)->layout == DemoLayout::Inspection)
            {
                // A single-frame capture has no later frame to publish pending surfaces.
                if (auto* baker = renderer_.Dynamic().ResolveSurfaceBaker())
                {
                    auto settings = baker->Settings();
                    settings.progressive = false;
                    baker->Configure(settings, false, false);
                }
            }

#endif
            PhysicsWorldConfig physCfg;
            physCfg.deterministicSingleThread = options_.Offscreen() || options_.headless;
            if (!runtime_.Physics().Initialize(physCfg))
                return Fail("Could not initialize the scene physics world.");
            runtime_.SyncPhysics();
            controller_.AttachPhysics(&runtime_.Physics());

            baseline_ = scene_.Serialize();
            if (options_.demo == "baseline")
                ResetCharacterState();
            else if (!LoadDemo(options_.demo, error))
                return Fail(error);

#if defined(_WIN32)
            if (options_.initialView)
            {
                if (*options_.initialView > demo_.views.size()) return Fail("Invalid --view for demo.");
                SelectView(*options_.initialView);
            }
            if (options_.initialCamera)
            {
                const auto& v = *options_.initialCamera;
                const Vector3f eye(v[0], v[1], v[2]), forward(v[3], v[4], v[5]);
                if (forward.LengthSQ() < 1e-6f || v[6] < 1 || v[6] > 179) return Fail("Invalid camera pose.");
                auto& cam = CameraComp();
                cam.rigMode_ = CameraRigMode::Free;
                cam.fovDeg_ = v[6];
                cam.Owner()->SetWorldPosition(eye);
                cam.Owner()->LookAt(eye + forward);
            }
#endif

            if (!options_.Offscreen())
            {
                input_.Attach(GEventDisPatcher);
#if defined(_WIN32)
                if (!EnableGui(CPlatform::MainScreen))
                    return Fail("Failed to initialize GUI.");
#endif
            }
#if defined(_WIN32)
            hostFiles_.push_back(loadedModelPath_.u8string());
            for (const auto* name : {"clouds.json", "ocean-detail.ktx2", "catalog.json"})
                if (fs::is_regular_file(demoDir_ / name))
                    hostFiles_.push_back((demoDir_ / name).u8string());
            generation_.SetHostFiles(hostFiles_, demoDir_);
            if (!options_.scenePath.empty() &&
                !generation_.Start(scene_, {{"path", options_.scenePath.u8string()}}, error))
                return Fail(error);
#endif
            return true;
        }
        catch (const std::exception& e)
        {
            return Fail(e.what());
        }
    }

    void Shutdown()
    {
#if defined(_WIN32)
        generation_.Shutdown();
        DiscardLoadingScene();
#endif
        inspection_.reset();
        if (agentServer_)
        {
            agentServer_->UnregisterCommand("scene.finalize");
            agentServer_->UnregisterCommand("demo.status");
            agentServer_->UnregisterCommand("render.profile");
            agentServer_->UnregisterCommand("demo.select");
            agentServer_->UnregisterCommand("demo.view");
            agentServer_ = nullptr;
        }
        characterCheckpoint_.Reset();
        agentBridge_.reset();
#if defined(_WIN32)
        SetRelativeMouseMode(false);
#else
        controls_.Reset();
#endif
        input_.Detach();
        controller_.DetachPhysics();
        runtime_.Physics().Shutdown();
        renderer_.Reset();
#if defined(_WIN32)
        proceduralGroundTex_.reset();
        textureGen_.reset();
#endif
        model_.Reset();
        assets_.reset();
    }

    void Update(float dt)
    {
        if (options_.Offscreen())
            return;

        renderer_.Update(scene_, dt);
        const float clampedDt = std::clamp(dt, 0.0f, 0.05f);
#if defined(_WIN32)
        if (clampedDt > 0.0f)
            smoothedMs_ = smoothedMs_ * 0.92f + clampedDt * 1000.0f * 0.08f;
#endif

        PullComponentOverrides();
        const CharacterMoveInput move = HandleInteractiveInput();
        auto& cam = CameraComp();
        const float targetFovDeg = (Mathf::PI / 3.0f + (controller_.HorizontalSpeed() > 3.5f ? 0.08f : 0.0f)) *
            (180.0f / Mathf::PI);
        if (cam.rigMode_ == CameraRigMode::Follow)
            cam.fovDeg_ += (targetFovDeg - cam.fovDeg_) * (1.0f - std::exp(-8.0f * clampedDt));
        StepCharacterAndCamera(inspection_ ? dt : clampedDt, move);
        input_.BeginNextFrame();
    }

#if defined(_WIN32)
    bool Loading() const { return generation_.Pending() || bool(staged_); }

    nlohmann::json CaptureSession() const
    {
        return {{"demo", demo_.Capture()}, {"ocean_time_s", OceanTime()},
                {"step_seconds", 1.0 / 60.0}, {"pre_roll_steps", 0}};
    }

    void DiscardLoadingScene()
    {
        renderer_.DiscardCandidate();
        staged_.reset();
        gpuReady_ = false;
    }

    void PrepareLoadingScene()
    {
        if (loadId_ != generation_.Id())
        {
            DiscardLoadingScene();
            loadId_ = generation_.Id();
            loadDevice_ = GRenderDevice->GetDeviceGeneration();
            loadingError_.clear();
        }
        if (loadDevice_ != GRenderDevice->GetDeviceGeneration())
            generation_.Fail("Render device changed while preparing scene");
        auto target = generation_.Poll(scene_);
        if (!target)
        {
            if (!generation_.Pending()) DiscardLoadingScene();
            return;
        }
        std::string error;
        if (!staged_)
        {
            const auto& context = generation_.Context();
            stagedDemo_ = DemoSession{};
            stagedOceanTime_ = context.value("ocean_time_s", 0.0);
            if (!std::isfinite(stagedOceanTime_) || stagedOceanTime_ < 0 ||
                context.value("pre_roll_steps", 0) != 0 || context.value("step_seconds", 1.0 / 60.0) != 1.0 / 60.0 ||
                (!context.empty() && !stagedDemo_.Restore(context.at("demo"), error)))
            {
                generation_.Fail(error.empty() ? "Invalid or unsupported scene time settings" : error);
                return;
            }
            staged_ = target;
        }
        if (!gpuReady_)
        {
            nlohmann::json progress;
            if (!renderer_.PrepareCandidate(*target, gpuReady_, progress, error, &model_))
                generation_.Fail(error.empty() ? "Scene resource preparation failed" : error);
            generation_.Report(progress);
            // The enclosing resource frame must be submitted before we can retire either renderer.
            return;
        }

        auto world = std::make_unique<PhysicsWorld>();
        PhysicsWorldConfig config;
        config.deterministicSingleThread = options_.Offscreen() || options_.headless;
        if (!world->Initialize(config) || !world->SyncFromScene(*target, [&](NodeId id) {
                const auto* node = target->FindById(id);
                return node ? renderer_.CandidateTerrainField(*node) : nullptr;
            }, &error))
        {
            generation_.Fail(error.empty() ? "Scene collision preparation failed" : error);
            return;
        }

        if (stagedDemo_.Mode().layout == DemoLayout::Inspection)
        {
            // Bind the rig, motions and audio catalogue against the candidate only.
            InspectionSession check(*target, *world, controller_, locomotion_);
            if (!check.Initialize(*model_.Skeleton(), demoDir_ / "catalog.json", nullptr, true, error))
            {
                generation_.Fail(error);
                return;
            }
        }
        // Defer the snapshot until the request can actually commit. Cancelled,
        // superseded and failed requests never enter the live history.
        auto undo = agentBridge_ ? agentBridge_->CaptureUndoState() : nlohmann::json{};
        if (agentBridge_) undo["scene_context"] = CaptureSession();
        if (!generation_.Commit(scene_)) return;
        inspection_.reset();
        controller_.DetachPhysics();
        renderer_.CommitCandidate();
        runtime_.AdoptPhysics(std::move(world));
        controller_.AttachPhysics(&runtime_.Physics());
        staged_.reset();
        gpuReady_ = false;
        demo_ = std::move(stagedDemo_);
        oceanEpoch_ = SimulationControl::Get().TotalSimTime() - stagedOceanTime_;
        RestoreCharacter();
        if (!ConfigureInspection(error) && GLog) GLog->Error("%s", error.c_str());
        SetRenderVisualizationCVar(PostProcessComp().visualizationMode_);
        SelectDemoNode();
        if (agentBridge_)
        {
            agentBridge_->Diagnostics().Invalidate();
            agentBridge_->CommitExternalEdit(std::move(undo), "scene.load_async");
        }
    }

    void ResourceFrame()
    {
        try { PrepareLoadingScene(); }
        catch (const std::exception& e) { generation_.Fail(e.what()); }
        if (!generation_.Pending())
        {
            const auto result = generation_.Status();
            if (result.at("state") == "failed") loadingError_ = result.at("error").get<std::string>();
        }
    }

    void RenderDesktop()
    {
        if (options_.Offscreen())
            return;

        GuiNewFrame();
        if (generation_.Pending() || !loadingError_.empty())
        {
            const auto status = generation_.Status();
            ImGui::SetNextWindowBgAlpha(0.94f);
            ImGui::Begin("Scene loading", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
            if (generation_.Pending())
            {
                const auto& cpu = status.at("cpu");
                ImGui::Text("CPU jobs  %u / %u", cpu.value("completed",0u), cpu.value("total",0u));
                if (status.contains("resources"))
                {
                    const auto& r = status.at("resources");
                    ImGui::Text("Models %u/%u   Materials %u/%u   Terrain %u/%u",
                        r.value("models_ready",0u),r.value("models",0u),r.value("surfaces_ready",0u),
                        r.value("surfaces",0u),r.value("terrains_ready",0u),r.value("terrains",0u));
                }
                if (ImGui::Button("Cancel")) generation_.Cancel();
            }
            else
            {
                ImGui::TextWrapped("%s", loadingError_.c_str());
                if (ImGui::Button("Dismiss")) loadingError_.clear();
            }
            ImGui::End();
        }
        else if (demo_.IsOcean() ? showOceanHud_ : showHud_)
            DrawHud();
        uint viewW = 0, viewH = 0;
        GRenderDevice->GetFrameBufferSize(viewW, viewH);
        profilerOverlay_.Draw({0.0f, 0.0f, static_cast<float>(viewW), static_cast<float>(viewH), 1.0f});
        std::string error;
        if (!DrawFrame(error))
        {
            // A deferred terrain edit can be invalid until the user fixes or
            // undoes it. Keep the session alive without publishing stale data.
            if (lastFrame_.recoverable) return;
            Fail(error);
            PostQuitMessage(EXIT_FAILURE);
        }
    }

    bool RunOffscreen()
    {
        if (!options_.scenePath.empty())
        {
            const auto start = std::chrono::steady_clock::now();
            while (generation_.Pending())
            {
                ResourceFrame();
                if (!GRenderDevice->FinishFrame()) return Fail("Scene upload failed");
                if (!staged_) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (std::chrono::steady_clock::now() - start > std::chrono::seconds(120))
                    generation_.Fail("Scene loading timed out");
            }
            const auto status = generation_.Status();
            if (!status.at("committed").get<bool>()) return Fail(status.value("error","Scene load failed"));
        }
        if (options_.smoke && !RunSmokeChecks())
            return false;
        if (!options_.smoke)
        {
            if (!options_.previewPose.empty())
                SimulatePreviewPose(options_.previewPose);
            if (!DrawFrame(lastError_))
                return Fail(lastError_);
        }

        if (!options_.pngPath.empty())
        {
            FramePixels frame;
            std::string error;
            if (!ReadRenderFrame(frame) || !SaveFramePixelsPng(frame, options_.pngPath, error))
                return Fail(error.empty() ? "Could not capture CharacterSample PNG." : error);
        }
        return true;
    }

#endif
    void RestoreCharacter()
    {
        BindCharacterCallbacks();
        // Runtime mesh metadata is deliberately not restored by the scene loader.
        UpdateCharacterMeshStats();
        runtime_.SyncPhysics();
        if (auto* cc = CharComp())
        {
            controller_.Reset(cc->position_, cc->facingYaw_);
            cc->positionDirty_ = false;
            cc->resetRequested_ = false;
        }
        PullComponentOverrides();
        locomotion_.Reset();
        locomotion_.Update(controller_, 0.0f);
        PushCharacterToScene();
        if (runtime_.Physics().IsInitialized())
            ApplyCameraCollisionToComponent(runtime_.Physics(), CameraComp(), 0.0f, true);
        input_.ClearAll();
    }

    void AttachAgent(AgentServer& server)
    {
        SceneAgentHooks hooks;
#if defined(_WIN32)
        hooks.captureSession = [this] { return CaptureSession(); };
        hooks.restoreSession = [this](const nlohmann::json& context) {
            std::string error;
            oceanEpoch_ = SimulationControl::Get().TotalSimTime() - context.at("ocean_time_s").get<double>();
            if ((!demo_.Restore(context.at("demo"), error) || !ConfigureInspection(error)) && GLog)
                GLog->Error("%s", error.c_str());
            SelectDemoNode();
        };
#endif
        hooks.onSceneRestored = [this](Scene&) { RestoreCharacter(); };
        hooks.onSceneMutated = [this](std::string_view) {
            SetRenderVisualizationCVar(PostProcessComp().visualizationMode_);
        };
        hooks.BindRenderer(renderer_);
        runtime_.BindTerrainPhysics(hooks);
        hooks.onQueryCharacterPhysics = [this]() -> nlohmann::json {
            const auto cs = controller_.CaptureState();
            return nlohmann::json{
                {"has_physics", controller_.HasPhysics()},
                {"grounded", cs.grounded},
                {"slope_deg", cs.slopeAngleDeg},
                {"sliding", cs.sliding},
                {"position", {cs.position.x, cs.position.y, cs.position.z}},
                {"velocity", {cs.velocity.x, cs.velocity.y, cs.velocity.z}},
                {"ground_normal", {cs.groundNormal.x, cs.groundNormal.y, cs.groundNormal.z}},
                {"resolved_orbit_distance", CameraComp().resolvedOrbitDistance_},
            };
        };
        agentBridge_ = std::make_unique<SceneAgentBridge>(scene_, std::move(hooks));
        agentBridge_->Attach(server);
        agentServer_ = &server;
#if defined(_WIN32)
        generation_.Attach(server, scene_);
        server.RegisterCommand({"scene.finalize", "scene", "Save the reviewed scene and verify its project inputs.",
            R"({"type":"object","properties":{"path":{"type":"string"}},"required":["path"]})"_schema,
            AgentPermission::AssetPersist, false},
            [this](const nlohmann::json& params, const AgentRequestContext&) {
                if (!params.contains("path") || !params["path"].is_string() || params["path"].empty())
                    return AgentResponse::Fail("invalid_params", "Expected a nonempty file path.");
                std::string error;
                const auto path = params.at("path").get<std::string>();
                if (Loading()) return AgentResponse::Fail("not_ready", "A scene load is in progress.");
                if (!renderer_.CheckSceneReady(scene_, error))
                    return AgentResponse::Fail("not_ready", error);
                if (!generation_.Finalize(scene_, path, CaptureSession(), error))
                    return AgentResponse::Fail("save_failed", error);
                return AgentResponse::Ok({{"path", path}, {"finalized", true}});
            });
#endif
        using json = nlohmann::json;
        server.RegisterCommand({"render.profile", "render", "Startup rendering profile, active mobile assets and overrides.",
            R"({"type":"object"})"_schema, AgentPermission::ReadOnly, false},
            [this](const json&, const AgentRequestContext&) {
                json result = options_.publication;
                result["profile"] = IsMobileRender() ? "mobile" : "desktop";
                result["renderer"] = options_.BackendName();
                result["config"] = IsMobileRender() ? "mobile.cfg" : "";
                result["mobile_reflections"] = UseMobileReflections();
                result["surface_mode"] = IsMobileRender() ? "archive" : "desktop";
                result["ray_tracing"] = GRenderDevice && GRenderDevice->GetCapabilities().rayTracing;
                auto& vars = GetCommandSystem();
                result["configured"] = json::object();
                result["overrides"] = json::object();
                for (const auto& name : vars.ListCVarNames(CVarFlags::Engine))
                {
                    const auto info = vars.DescribeCVar(name);
                    if (!info || info->source == CVarSource::Default || name.rfind("r.", 0) != 0) continue;
                    auto& dest = result[info->source == CVarSource::ConfigFile ? "configured" : "overrides"];
                    std::visit([&](const auto& value) { dest[name] = value; }, info->value);
                }
                return AgentResponse::Ok(std::move(result));
            });
        server.RegisterCommand({"demo.status", "demo", "Current demo, view and controlled actor.",
            R"({"type":"object"})"_schema, AgentPermission::ReadOnly, false},
            [this](const json&, const AgentRequestContext&) {
                json result = {{"id", demo_.Mode().id}, {"group", demo_.Group().id}, {"mode", demo_.Mode().mode},
                    {"views", demo_.views.size()}, {"view", demo_.view}, {"controlled", demo_.IsOcean() ? "camera" : "human"}};
                if (inspection_)
                    result.update(inspection_->Status());
#if defined(GA_PLATFORM_ANDROID)
                const auto& clips = locomotion_.Clips();
                result["clips"] = {{"idle", clips.idleName}, {"walk", clips.walkName}, {"run", clips.runName},
                                   {"jump", clips.jumpStartName}, {"air", clips.jumpLoopName}};
                result["touch"] = controls_.Status();
#endif
                return AgentResponse::Ok(result);
            });
        server.RegisterCommand({"demo.select", "demo", "Load or reset a packaged CharacterSample scene.",
            R"({"properties":{"id":{"type":"string"}},"required":["id"],"type":"object"})"_schema,
            AgentPermission::RuntimeMutate, false},
            [this](const json& p, const AgentRequestContext&) {
                std::string error;
                if (!p.contains("id") || !p["id"].is_string())
                    return AgentResponse::Fail("invalid_params", "Expected a demo id.");
                if (!LoadDemo(p["id"].get<std::string>(), error))
                    return AgentResponse::Fail("demo_load_failed", error);
                return AgentResponse::Ok({{"id", demo_.Mode().id}, {"views", demo_.views.size()}, {"view", demo_.view}});
            });
        server.RegisterCommand({"demo.view", "demo", "Select a fixed camera (1-based), or 0 to follow.",
            R"({"properties":{"index":{"type":"integer"}},"required":["index"],"type":"object"})"_schema,
            AgentPermission::RuntimeMutate, false},
            [this](const json& p, const AgentRequestContext&) {
                if (!p.contains("index") || !p["index"].is_number_integer() || p["index"] < 0 ||
                    p["index"] > demo_.views.size())
                    return AgentResponse::Fail("invalid_params", "Invalid demo camera index.");
                SelectView(p["index"].get<size_t>());
                return AgentResponse::Ok({{"id", demo_.Mode().id}, {"view", demo_.view}});
            });

        characterCheckpoint_ = ScopedCheckpointProvider(CheckpointRegistry::Get(), "character_physics", CharacterState());
        SelectDemoNode();
    }

#if defined(GA_PLATFORM_ANDROID)
    void Touch(const TouchEvent& event) { controls_.Touch(event, demo_, inspection_ && inspection_->IsWalker()); }
    void CancelTouches()
    {
        controls_.Reset();
        input_.ClearAll();
    }

    const std::string& LastError() const { return lastError_; }
    bool Render(bool includeUi, std::string& error)
    {
        const bool ok = DrawFrame(error);
        if (includeUi)
            controls_.Draw(demo_, inspection_ && inspection_->IsWalker(),
                PostProcessComp().reflections_.planar, ok ? demoError_ : error);
        return ok;
    }

    // Surface loss can happen without an Agent. Keep CPU state separately and
    // never carry objects from the old render device into the new generation.
    nlohmann::json SaveSession()
    {
        return {{"scene", scene_.Serialize(AgentDetailLevel::Full)}, {"character", CharacterState().save()}};
    }

    bool ResumeSession(const nlohmann::json& data, std::string& error)
    {
        if (!scene_.Deserialize(data.at("scene"), error))
            return false;
        BindCharacterCallbacks();
        UpdateCharacterMeshStats();
        EnvComp().MarkEnvironmentDirty();
        SetRenderVisualizationCVar(PostProcessComp().visualizationMode_);
        if (!runtime_.FlushTerrain(true, error) || !CharacterState().restore(data.at("character"), error))
            return false;
        if (agentBridge_) agentBridge_->ResetForNewScene();
        return true;
    }
#endif

private:
    double OceanTime() const
    {
        return (std::max)(0.0, SimulationControl::Get().TotalSimTime() - oceanEpoch_);
    }

    CheckpointProvider CharacterState()
    {
        using json = nlohmann::json;
        return CheckpointProvider{
                [this]() -> nlohmann::json {
                    const auto cs = controller_.CaptureState();
                    json state = {
                        {"demo", demo_.Capture()},
                        {"animation", locomotion_.Capture()},
                        {"orbit_goals", {CameraComp().orbitGoalYaw_, CameraComp().orbitGoalPitch_,
                                         CameraComp().orbitTargetDistance_}},
                        {"position", {cs.position.x, cs.position.y, cs.position.z}},
                        {"velocity", {cs.velocity.x, cs.velocity.y, cs.velocity.z}},
                        {"facing_yaw", cs.facingYaw},
                        {"grounded", cs.grounded},
                        {"just_jumped", cs.justJumped},
                        {"just_landed", cs.justLanded},
                        {"wants_sprint", cs.wantsSprint},
                        {"coyote_timer", cs.coyoteTimer},
                        {"jump_buffer_timer", cs.jumpBufferTimer},
                        {"landing_timer", cs.landingTimer},
                        {"ground_normal", {cs.groundNormal.x, cs.groundNormal.y, cs.groundNormal.z}},
                        {"slope_angle_deg", cs.slopeAngleDeg},
                        {"sliding", cs.sliding},
                        {"resolved_orbit_distance", CameraComp().resolvedOrbitDistance_},
                    };
                    if (!scene_.ComponentNodes("Ocean")->empty())
                        state["ocean_time_s"] = OceanTime();
                    if (inspection_)
                        state["inspection"] = inspection_->Capture();
                    return state;
                },
                [this](const nlohmann::json& data, std::string& error) -> bool {
                    if (!data.is_object())
                        return true;
                    const double savedOceanTime = data.value("ocean_time_s", 0.0);
                    if (!std::isfinite(savedOceanTime) || savedOceanTime < 0)
                    {
                        error = "Invalid ocean time in checkpoint.";
                        return false;
                    }
                    if (data.contains("demo") && !demo_.Restore(data.at("demo"), error))
                        return false;
                    if (!runtime_.SyncPhysics(error))
                        return false;
                    // Reuse the live runtime so restoring a checkpoint advances
                    // its event epoch and invalidates previously issued cursors.
                    if ((demo_.Mode().layout == DemoLayout::Inspection) != bool(inspection_) && !ConfigureInspection(error))
                        return false;
                    if (inspection_ && !inspection_->RestoreMotion(data.at("inspection"), error))
                        return false;
                    CharacterControllerState cs = controller_.CaptureState();
                    if (data.contains("position") && data["position"].is_array() && data["position"].size() >= 3)
                        cs.position = Vector3f(data["position"][0].get<float>(), data["position"][1].get<float>(), data["position"][2].get<float>());
                    if (data.contains("velocity") && data["velocity"].is_array() && data["velocity"].size() >= 3)
                        cs.velocity = Vector3f(data["velocity"][0].get<float>(), data["velocity"][1].get<float>(), data["velocity"][2].get<float>());
                    cs.facingYaw = data.value("facing_yaw", cs.facingYaw);
                    cs.grounded = data.value("grounded", cs.grounded);
                    cs.justJumped = data.value("just_jumped", cs.justJumped);
                    cs.justLanded = data.value("just_landed", cs.justLanded);
                    cs.wantsSprint = data.value("wants_sprint", cs.wantsSprint);
                    cs.coyoteTimer = data.value("coyote_timer", cs.coyoteTimer);
                    cs.jumpBufferTimer = data.value("jump_buffer_timer", cs.jumpBufferTimer);
                    cs.landingTimer = data.value("landing_timer", cs.landingTimer);
                    if (data.contains("ground_normal") && data["ground_normal"].is_array() && data["ground_normal"].size() >= 3)
                        cs.groundNormal = Vector3f(data["ground_normal"][0].get<float>(), data["ground_normal"][1].get<float>(), data["ground_normal"][2].get<float>());
                    cs.slopeAngleDeg = data.value("slope_angle_deg", cs.slopeAngleDeg);
                    cs.sliding = data.value("sliding", cs.sliding);
                    PullComponentOverrides();
                    controller_.RestoreState(cs);
                    if (data.contains("animation") && !locomotion_.Restore(data.at("animation"), error))
                        return false;
                    if (inspection_ && !inspection_->RestorePoseAndAudio(data.at("inspection"), error))
                        return false;
                    auto& cam = CameraComp();
                    if (data.contains("orbit_goals"))
                    {
                        const auto& goals = data.at("orbit_goals");
                        cam.orbitGoalYaw_ = goals.at(0);
                        cam.orbitGoalPitch_ = goals.at(1);
                        cam.orbitTargetDistance_ = goals.at(2);
                    }
                    cam.resolvedOrbitDistance_ = data.value("resolved_orbit_distance", cam.orbitDistance_);
                    ApplyCameraCollisionToComponent(runtime_.Physics(), cam, 0.0f, false);
                    // The host restores simulation settings, but its global
                    // counter keeps advancing. Restore only the ocean clock.
                    oceanEpoch_ = SimulationControl::Get().TotalSimTime() - savedOceanTime;
                    PushCharacterToScene();
                    return true;
                },
                CheckpointProvider::Phase::Dependent,
            };
    }

    bool LoadDemo(const std::string& id, std::string& error)
    {
        if (!DemoSession::Load(demoDir_, id, baseline_, scene_, demo_, error))
            return false;
        oceanEpoch_ = SimulationControl::Get().TotalSimTime();
        renderer_.Particles().Reset();
#if defined(_WIN32)
        SetRelativeMouseMode(false);
        loadingError_.clear();
#else
        controls_.Reset();
#endif
        BindCharacterCallbacks();
        UpdateCharacterMeshStats();
        auto& pp = PostProcessComp();
        if (options_.vizOverride) pp.visualizationMode_ = *options_.vizOverride;
        if (options_.shadowOverride) pp.shadowMode_ = *options_.shadowOverride;
        if (options_.rtaoOverride) pp.rtao_.enabled = *options_.rtaoOverride;
        SetRenderVisualizationCVar(pp.visualizationMode_);
        EnvComp().MarkEnvironmentDirty();
        ResetCharacterState();
        demo_.ApplyView(CameraComp(), demo_.view);
        if (!ConfigureInspection(error))
            return false;
        if (agentBridge_)
            agentBridge_->ResetForNewScene();
        SelectDemoNode();
        return true;
    }

    void SelectDemoNode()
    {
        if (auto* node = scene_.FindByPath(demo_.IsOcean() ? "/Ocean" : "/Character"))
            inspector_.SelectNode(node->Id());
    }

    bool ConfigureInspection(std::string& error)
    {
        inspection_.reset();
        if (demo_.Mode().layout != DemoLayout::Inspection)
            return true;
        auto session = std::make_unique<InspectionSession>(scene_, runtime_.Physics(), controller_, locomotion_);
        session->publish = [this](float dt) {
            if (dt > 0)
                PublishCharacterAndCamera(dt);
            return CharacterWorldMatrix();
        };
        if (!session->Initialize(*model_.Skeleton(), demoDir_ / "catalog.json", agentServer_,
                options_.headless || options_.Offscreen(), error))
            return false;
        inspection_ = std::move(session);
        return true;
    }

    Vector3f FollowTarget()
    {
        const auto* cc = CharComp();
        float anchor = cc ? cc->targetAnchorHeight_ : 1.25f;
        return inspection_ ? inspection_->FollowTarget(anchor) : controller_.Position() + Vector3f(0, 0, anchor);
    }

    void SelectView(size_t index)
    {
        auto& camera = CameraComp();
        if (inspection_)
            inspection_->ResetListener();
        if (index == 0)
            camera.orbitTarget_ = camera.orbitGoalTarget_ = FollowTarget();
        demo_.ApplyView(camera, index);
        if (index == 0 && runtime_.Physics().IsInitialized())
            ApplyCameraCollisionToComponent(runtime_.Physics(), camera, 0, true);
        if (agentBridge_)
            agentBridge_->NotifyExternalChange("demo.view");
    }

    void BuildDefaultScene()
    {
        scene_.Clear(false);

        SceneNode& camNode = scene_.CreateNode("MainCamera", &scene_.Root(), SceneNodeFlags::Locked);
        auto& cam = camNode.AddComponent<CameraComponent>();
        cam.isPrimary_ = true;
        cam.fovDeg_ = 60.0f;
        cam.nearPlane_ = 0.1f;
        cam.farPlane_ = 500.0f;
        cam.rigMode_ = CameraRigMode::Follow;
        cam.orbitYaw_ = cam.orbitGoalYaw_ = -Mathf::HALF_PI;
        cam.orbitPitch_ = cam.orbitGoalPitch_ = 0.28f;
        cam.orbitDistance_ = cam.orbitTargetDistance_ = 4.4f;
        cam.minPitch_ = -0.25f;
        cam.maxPitch_ = 1.25f;
        cam.minDistance_ = 1.8f;
        cam.maxDistance_ = 12.0f;
        cam.minEyeZ_ = 0.25f;
        cam.smoothRate_ = 14.0f;
        cam.orbitTarget_ = cam.orbitGoalTarget_ = Vector3f(0.0f, 0.0f, 1.25f);
        cam.SyncNodeFromRig();

        SceneNode& sunNode = scene_.CreateNode("SunLight", &scene_.Root(), SceneNodeFlags::Locked);
        auto& sun = sunNode.AddComponent<LightComponent>();
        sun.lightType_ = LightType::Directional;
        sun.color_ = Vector3f(1.0f, 0.96f, 0.89f);
        sun.intensity_ = 2.6f;
        sun.castShadows_ = true;
        sun.shadowBoundsRadius_ = 4.5f;
        sun.shadowNormalBias_ = 1.5f;
        sun.shadowBias_ = 0.00025f;
        sun.shadowTexelSnapping_ = true;
        sun.priority_ = 100;
        std::string err;
        sun.SetDirectionToLight({0.45f, -0.55f, 0.70f}, err);

        SceneNode& envNode = scene_.CreateNode("Environment", &scene_.Root(), SceneNodeFlags::Locked);
        auto& env = envNode.AddComponent<EnvironmentComponent>();
        env.mode_ = SceneEnvironmentMode::OutdoorDay;
        env.settings_ = MakeEnvironmentPreset(EnvironmentPreset::OutdoorDay);
        env.settings_.sunDirection = sun.DirectionToLight();
        env.showSky_ = true;
        env.infiniteGroundEnabled_ = true;
        env.MarkEnvironmentDirty();

        SceneNode& ppNode = scene_.CreateNode("PostProcess", &scene_.Root(), SceneNodeFlags::Locked);
        auto& pp = ppNode.AddComponent<PostProcessComponent>();
        pp.exposureEv_ = -0.3f;
        pp.fxaaEnabled_ = true;
        pp.shadowMode_ = SceneShadowMode::ShadowMap;
        pp.visualizationMode_ = RenderVisualizationMode::Lit;

        SceneNode& charNode = scene_.CreateNode("Character", &scene_.Root(), SceneNodeFlags::Locked);
        auto& charModel = charNode.AddComponent<ModelComponent>();
        charModel.source_ = ModelSource::External;
        charModel.externalKey_ = "main_character";
        charNode.AddComponent<CharacterControllerComponent>();
        BindCharacterCallbacks();

        if (!options_.terrainPreset.empty())
        {
            cam.farPlane_ = 1200.0f;
            SceneNode& terrNode = scene_.CreateNode("Terrain", &scene_.Root());
            auto& terr = terrNode.AddComponent<TerrainComponent>();
            terr.preset_ = options_.terrainPreset;
            terr.MarkTerrainDirty();
        }
    }

    void BindCharacterCallbacks()
    {
        if (auto* cc = CharComp())
        {
            cc->onReset = [this]() {
                ResetCharacterState();
            };
        }
    }

    CameraComponent& CameraComp()
    {
        if (auto* c = scene_.FindPrimaryCamera())
            return *c;
        SceneNode& n = scene_.CreateNode("MainCamera", &scene_.Root(), SceneNodeFlags::Locked);
        return n.AddComponent<CameraComponent>();
    }

    EnvironmentComponent& EnvComp()
    {
        if (auto* e = scene_.FindFirstComponent<EnvironmentComponent>(false))
            return *e;
        SceneNode& n = scene_.CreateNode("Environment", &scene_.Root(), SceneNodeFlags::Locked);
        return n.AddComponent<EnvironmentComponent>();
    }

    PostProcessComponent& PostProcessComp()
    {
        if (auto* p = scene_.FindFirstComponent<PostProcessComponent>(false))
            return *p;
        SceneNode& n = scene_.CreateNode("PostProcess", &scene_.Root(), SceneNodeFlags::Locked);
        return n.AddComponent<PostProcessComponent>();
    }

    CharacterControllerComponent* CharComp()
    {
        if (SceneNode* n = scene_.FindByPath("/Character"))
            return n->GetComponent<CharacterControllerComponent>();
        return scene_.FindFirstComponent<CharacterControllerComponent>(false);
    }

    void ResetCharacterState()
    {
        auto* cc = CharComp();
        if (cc)
        {
            cc->resetRequested_ = false;
            cc->positionDirty_ = false;
        }
        runtime_.SyncPhysics();
        Vector3f spawnPos = demo_.spawn;
        float terrainZ = 0.0f;
        if (runtime_.Physics().IsInitialized() && runtime_.Physics().SampleTerrainHeight(spawnPos.x, spawnPos.y, terrainZ))
            spawnPos.z = terrainZ;
        const float anchor = cc ? cc->targetAnchorHeight_ : 1.25f;
        controller_.Reset(spawnPos, demo_.yaw);
        locomotion_.Reset();
        auto& cam = CameraComp();
        cam.orbitYaw_ = cam.orbitGoalYaw_ = demo_.yaw;
        cam.orbitPitch_ = cam.orbitGoalPitch_ = 0.28f;
        cam.orbitDistance_ = cam.orbitTargetDistance_ = 4.4f;
        cam.orbitTarget_ = cam.orbitGoalTarget_ = controller_.Position() + Vector3f(0.0f, 0.0f, anchor);
        cam.SyncNodeFromRig();
        if (runtime_.Physics().IsInitialized())
            ApplyCameraCollisionToComponent(runtime_.Physics(), cam, 0.0f, true);
        input_.ClearAll();
        PushCharacterToScene();
    }

    void PullComponentOverrides()
    {
        if (auto* cc = CharComp())
        {
            controller_.config.walkSpeed = cc->walkSpeed_;
            controller_.config.runSpeed = cc->runSpeed_;
            controller_.config.jumpSpeed = cc->jumpSpeed_;
            controller_.config.capsuleRadius = cc->capsuleRadius_;
            controller_.config.capsuleHeight = cc->capsuleHeight_;
            controller_.config.maxSlopeDeg = cc->maxSlopeDeg_;
            controller_.config.maxStepHeight = cc->maxStepHeight_;
            controller_.config.stickToFloorStepDown = cc->stickToFloorStepDown_;
            if (cc->resetRequested_)
            {
                cc->resetRequested_ = false;
                ResetCharacterState();
            }
            if (cc->positionDirty_)
            {
                cc->positionDirty_ = false;
                CharacterControllerState cs = controller_.CaptureState();
                cs.position = cc->position_;
                cs.facingYaw = cc->facingYaw_;
                controller_.RestoreState(cs);
            }
        }
    }

    void PushCharacterToScene()
    {
        if (SceneNode* charNode = scene_.FindByPath("/Character"))
        {
            const Vector3f pos = controller_.Position();
            charNode->SetLocalPosition(pos);
            charNode->SetLocalRotation(Quaternionf(Vector3f::UNIT_Z, controller_.FacingYaw() + Mathf::HALF_PI));
            if (auto* cc = charNode->GetComponent<CharacterControllerComponent>())
            {
                cc->position_ = pos;
                cc->velocity_ = controller_.Velocity();
                cc->horizontalSpeed_ = controller_.HorizontalSpeed();
                cc->facingYaw_ = controller_.FacingYaw();
                cc->grounded_ = controller_.IsGrounded();
                cc->groundNormal_ = controller_.GroundNormal();
                cc->slopeAngleDeg_ = controller_.SlopeAngleDeg();
                cc->sliding_ = controller_.IsSliding();
                cc->locomotionState_ = LocomotionStateName(locomotion_.State());
            }
        }
    }

    bool Fail(const std::string& message)
    {
        lastError_ = message;
        std::cerr << message << '\n';
        if (GLog)
            GLog->Error("%s", message.c_str());
        return false;
    }

    bool LoadCharacterAndAnimations(std::string& error)
    {
        fs::path modelFile = options_.modelPath;
        if (IsMobileRender()) modelFile = options_.assetsDir / "Xbot.glb";
        if (modelFile.empty())
        {
            modelFile = ResolveFirstExisting({
                options_.assetsDir / "Xbot.glb",
#if defined(_WIN32)
                options_.assetsDir.parent_path() / "Xbot.glb",
                fs::current_path() / "dev/data/sample/character/Xbot.glb",
                options_.assetsDir.parent_path() / "../../dev/data/sample/character/Xbot.glb",
#endif
            });
        }
        if (modelFile.empty())
        {
            error = "Character model Xbot.glb not found. Run tools/fetch_character_assets.ps1 or pass --model.";
            return false;
        }
        loadedModelPath_ = modelFile;

        GltfSkinnedScene scene;
        if (!LoadGltfSkinnedScene(modelFile, scene, error))
            return false;
        if (!model_.CreateFromGltf(scene, error))
            return false;

        if (auto* cc = CharComp())
            cc->targetAnchorHeight_ = std::clamp(model_.CharacterHeight() * 0.72f, 0.8f, 1.8f);
        if (SceneNode* n = scene_.FindByPath("/Character"))
        {
            if (auto* m = n->GetComponent<ModelComponent>())
                m->assetPath_ = modelFile.u8string();
        }
        UpdateCharacterMeshStats();
        allClips_ = std::move(scene.animations);

        fs::path animDir = options_.animDir;
        if (animDir.empty())
        {
            animDir = ResolveFirstExisting({
                modelFile.parent_path() / "animations",
                options_.assetsDir / "animations",
            });
        }
        if (!animDir.empty() && fs::is_directory(animDir))
        {
            std::vector<fs::path> files;
            for (const auto& entry : fs::directory_iterator(animDir))
            {
                if (!entry.is_regular_file())
                    continue;
                const std::string ext = LowerExt(entry.path());
                if (ext == ".fbx" || ext == ".glb" || ext == ".gltf")
                    files.push_back(entry.path());
            }
            std::sort(files.begin(), files.end());

            Animation::RetargetOptions retargetOpts;
            retargetOpts.stripRootHorizontalMotion = true;
            retargetOpts.alignRestPose = true;
            retargetOpts.sampleRateHz = 30.0;

            for (const auto& f : files)
            {
                if (fs::equivalent(f, modelFile))
                    continue;
                std::string stemLower = f.stem().u8string();
                std::transform(stemLower.begin(), stemLower.end(), stemLower.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                Animation::RetargetOptions fileRetargetOpts = retargetOpts;
                if (stemLower.find("jump") != std::string::npos ||
                    stemLower.find("fall") != std::string::npos ||
                    stemLower.find("air") != std::string::npos)
                {
                    fileRetargetOpts.stripRootVerticalMotion = true;
                }

                std::vector<Animation::NamedAnimationClip> imported;
                std::string animErr;
                const std::string ext = LowerExt(f);
                const bool ok = (ext == ".fbx")
                    ? Animation::LoadRetargetedFbxClips(f, model_.Skeleton(), fileRetargetOpts, imported, animErr)
                    : LoadRetargetedGltfClips(f, model_.Skeleton(), fileRetargetOpts, imported, animErr);
                if (ok)
                {
#if defined(_WIN32)
                    hostFiles_.push_back(f.u8string());
#endif
                    for (auto& clip : imported)
                        allClips_.push_back(std::move(clip));
                }
                else if (GLog)
                {
                    GLog->Warning("Skipped external animation %s: %s", f.u8string().c_str(), animErr.c_str());
                }
            }
        }

        locomotion_.BindClips(allClips_, model_.Skeleton());
        return true;
    }

#if defined(_WIN32)
    void TryInitProceduralGround(const fs::path& exeDir)
    {
        const bool vk = options_.renderer == RendererType::Vulkan;
        const auto texPack = FindShaderPack(exeDir, "texturegen", vk);
        if (texPack.empty())
            return;

        renderer_.Dynamic().SetTexturePackPath(texPack);
        try
        {
            textureGen_ = std::make_unique<TextureGenerator>(texPack);
            renderer_.SetTextureGenerator(textureGen_.get());
            TextureGraph g;
            auto fbm = g.FBM(5, 0.5f, 4);
            auto warped = g.Warp(g.Voronoi(6, 0.85f), fbm, 0.14f);
            g.Output(g.GradientMap(warped, {"#47525E", "#5C6875", "#76828E"}));

            TextureGenParams p;
            p.width = p.height = 512;
            p.seed = 108;
            p.tileable = true;
            proceduralGroundTex_ = textureGen_->Generate(g, p);
        }
        catch (const std::exception& e)
        {
            if (GLog)
                GLog->Warning("Procedural ground texture unavailable: %s", e.what());
        }
    }

#endif
    CharacterMoveInput HandleInteractiveInput()
    {
#if defined(_WIN32)
        const bool releaseRequested = input_.WasKeyPressed(KeyEvent::KEYCODE_ESCAPE) ||
            input_.WasKeyPressed(KeyEvent::KEYCODE_MENU);
        const bool releasedThisFrame = releaseRequested && IsRelativeMouseMode();
        if (releaseRequested)
            SetRelativeMouseMode(false);

        if (input_.WasKeyPressed(KeyEvent::KEYCODE_F1))
        {
            bool& visible = demo_.IsOcean() ? showOceanHud_ : showHud_;
            visible = !visible;
        }
        const bool reset = input_.WasKeyPressed(KeyEvent::KEYCODE_R);
#else
        const auto touch = controls_.Consume();
        if (!touch.demo.empty())
        {
            demoError_.clear();
            LoadDemo(touch.demo, demoError_);
            return {};
        }
        if (touch.camera)
            SelectView((demo_.view + 1) % (demo_.views.size() + 1));
        if (inspection_ && touch.switchActor)
            inspection_->SwitchActor();
        if (inspection_ && touch.door)
            inspection_->ToggleDoor(demoError_);
        if (touch.togglePlanar)
        {
            auto& pp = PostProcessComp();
            auto before = agentBridge_ ? agentBridge_->CaptureUndoState() : nlohmann::json();
            if (pp.ApplyPatch({{"reflections", {{"planar", !pp.reflections_.planar}}}},
                              false, demoError_) && agentBridge_)
                agentBridge_->CommitExternalEdit(std::move(before), "ui.reflections");
        }
        const bool reset = touch.reset || input_.WasKeyPressed(KeyEvent::KEYCODE_R);
#endif
        if (reset)
        {
            if (inspection_)
            {
                demoError_.clear();
                LoadDemo(demo_.Mode().id, demoError_);
            }
            else
            {
                ResetCharacterState();
                demo_.ApplyView(CameraComp(), demo_.view);
                for (auto* effect : scene_.FindComponents<ParticleEffectComponent>())
                    effect->Restart();
            }
        }

        auto& cam = CameraComp();
        const bool follow = cam.rigMode_ == CameraRigMode::Follow;
#if defined(_WIN32)
        if (!follow && IsRelativeMouseMode())
            SetRelativeMouseMode(false);
        const bool imguiWantsMouse = ImGui::GetCurrentContext() &&
            (ImGui::GetIO().WantCaptureMouse || ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow));
        if (follow && !releasedThisFrame && !IsRelativeMouseMode() && !imguiWantsMouse &&
            input_.WasMouseButtonPressed(InputState::MouseButton::Left))
        {
            SetRelativeMouseMode(true);
        }

        const float sens = CharComp() ? CharComp()->mouseSensitivity_ : 0.0028f;
        if (demo_.IsOcean() && cam.rigMode_ == CameraRigMode::Free && !imguiWantsMouse)
        {
            const bool look = input_.IsMouseButtonDown(InputState::MouseButton::Right);
            LookOverOcean(look ? -input_.MoveDeltaX() * sens : 0.f,
                          look ? input_.MoveDeltaY() * sens : 0.f, input_.WheelDelta());
        }
        if (follow && IsRelativeMouseMode())
        {
            cam.AddOrbitDelta(-input_.RawDeltaX() * sens, input_.RawDeltaY() * sens, false);
            cam.AddZoomDelta(input_.WheelDelta(), false);
        }
        else if (follow && !imguiWantsMouse)
        {
            if (input_.IsMouseButtonDown(InputState::MouseButton::Right))
                cam.AddOrbitDelta(-input_.MoveDeltaX() * sens, input_.MoveDeltaY() * sens, false);
            cam.AddZoomDelta(input_.WheelDelta(), false);
        }

        const bool imguiWantsKeyboard = !IsRelativeMouseMode() &&
            ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard;
#else
        if (demo_.IsOcean() && cam.rigMode_ == CameraRigMode::Free)
            LookOverOcean(touch.yaw, touch.pitch, touch.zoom);
        if (follow)
        {
            cam.AddOrbitDelta(touch.yaw, touch.pitch, false);
            cam.AddZoomDelta(touch.zoom, false);
        }
        constexpr bool imguiWantsKeyboard = false;
#endif
        CharacterMoveInput move{};
        move.cameraForwardXY = cam.GetForwardXY();
        move.cameraRightXY = cam.GetRightXY();
        if (!imguiWantsKeyboard)
        {
            if (demo_.IsOcean())
                for (unsigned i = 0; i <= demo_.views.size() && i < 10; ++i)
                    if (input_.WasKeyPressed(KeyEvent::KEYCODE_0 + i))
                        SelectView(i);
            if (input_.IsKeyDown(KeyEvent::KEYCODE_W) || input_.IsKeyDown(KeyEvent::KEYCODE_UP))
                move.moveForward += 1.0f;
            if (input_.IsKeyDown(KeyEvent::KEYCODE_S) || input_.IsKeyDown(KeyEvent::KEYCODE_DOWN))
                move.moveForward -= 1.0f;
            if (input_.IsKeyDown(KeyEvent::KEYCODE_D) || input_.IsKeyDown(KeyEvent::KEYCODE_RIGHT))
                move.moveRight += 1.0f;
            if (input_.IsKeyDown(KeyEvent::KEYCODE_A) || input_.IsKeyDown(KeyEvent::KEYCODE_LEFT))
                move.moveRight -= 1.0f;
            if (inspection_)
            {
                if (input_.WasKeyPressed(KeyEvent::KEYCODE_TAB))
                    inspection_->SwitchActor();
                if (input_.WasKeyPressed(KeyEvent::KEYCODE_E))
                    inspection_->ToggleDoor(demoError_);
            }
            move.sprint = input_.IsKeyDown(KeyEvent::KEYCODE_SHIFT);
            move.jumpPressed = input_.WasKeyPressed(KeyEvent::KEYCODE_SPACE);
        }
#if defined(GA_PLATFORM_ANDROID)
        move.moveForward = std::clamp(move.moveForward + touch.forward, -1.0f, 1.0f);
        move.moveRight = std::clamp(move.moveRight + touch.right, -1.0f, 1.0f);
        move.jumpPressed |= touch.jump;
        move.sprint |= touch.sprint;
#endif
        return move;
    }

    void LookOverOcean(float yawDelta, float pitchDelta, float zoom)
    {
        auto& camera = CameraComp();
        if (yawDelta != 0 || pitchDelta != 0)
        {
            const auto f = camera.GetForward();
            const float yaw = std::atan2(f.y, f.x) + yawDelta;
            const float pitch = std::clamp(std::asin(std::clamp(f.z, -1.f, 1.f)) - pitchDelta, -1.54f, 1.54f);
            const float cp = std::cos(pitch);
            camera.Owner()->LookAt(camera.GetEye() + Vector3f(cp * std::cos(yaw), cp * std::sin(yaw), std::sin(pitch)));
        }
        if (zoom != 0)
            camera.fovDeg_ = std::clamp(camera.fovDeg_ - 3.f * zoom, 20.f, 90.f);
    }

    void StepCharacterAndCamera(float dt, const CharacterMoveInput& move)
    {
        GA_PROFILE_SCOPE_CAT("StepCharacterAndCamera", ProfileCategory::Update);
        if (inspection_)
        {
            std::string error;
            if (!inspection_->Advance(dt, move, error) && demoError_ != error)
            {
                demoError_ = error;
                Fail(error);
            }
            return;
        }
        // The hidden actor has no collision plane on the open ocean. Keep the
        // orbit anchor fixed and let the free camera explore the wave field.
        if (demo_.IsOcean())
        {
            auto& camera = CameraComp();
            if (camera.rigMode_ != CameraRigMode::Free)
                camera.StepRig(dt);
            else if (move.moveForward != 0 || move.moveRight != 0)
            {
                const auto direction = camera.GetForward() * move.moveForward + camera.GetRightXY() * move.moveRight;
                auto eye = camera.GetEye() + direction * (dt * (move.sprint ? 35.f : 6.f));
                eye.z = (std::max)(eye.z, EnvComp().atmosphere_.seaLevelM + 1.25f);
                camera.Owner()->SetWorldPosition(eye);
            }
            return;
        }
        // A failed deferred height source may leave the previous surface visible.
        // Do not integrate gravity or movement without its collision world.
        if (!runtime_.SyncPhysics())
            return;
        controller_.Update(move, dt);
        locomotion_.Update(controller_, dt);
        PublishCharacterAndCamera(dt);
    }

    void PublishCharacterAndCamera(float dt)
    {
        PushCharacterToScene();
        auto& cam = CameraComp();
        if (cam.rigMode_ == CameraRigMode::Follow)
        {
            cam.orbitGoalTarget_ = FollowTarget();
            cam.StepRig(dt);
            if (runtime_.Physics().IsInitialized())
                ApplyCameraCollisionToComponent(runtime_.Physics(), cam, dt, false);
        }
    }

    void UpdateCharacterMeshStats()
    {
        if (auto* node = scene_.FindByPath("/Character"))
            if (auto* model = node->GetComponent<ModelComponent>())
                model->SetStats(model_.RestBounds(), model_.VertexCount(), model_.TotalIndexCount() / 3,
                    model_.SubMeshCount(), 1, true);
    }

    Matrix4f CharacterWorldMatrix() const
    {
        const Vector3f pos = controller_.Position() + Vector3f(0.0f, 0.0f, model_.GroundOffsetZ());
        return Matrix4f::RotateZ(controller_.FacingYaw() + Mathf::HALF_PI) * Matrix4f::Translate(pos);
    }

    bool DrawFrame(std::string& error)
    {
        PullComponentOverrides();
        uint width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        SceneViewRequest view(width, height);
        if (!scene_.ComponentNodes("Ocean")->empty())
            view.oceanTime = OceanTime();
        // Hidden RenderDoc sessions still capture ordinary presented frames.
        view.synchronousTerrain = options_.Offscreen() || (options_.headless && !options_.renderDoc);
        // An explicit async override is used by performance captures. Keep the
        // usual deterministic headless diagnostics for all other sessions.
        view.exactGpuStats = view.synchronousTerrain && GetGpuDrivenSettings().readbackMode != "async";
        view.observer = agentBridge_ ? &agentBridge_->Diagnostics() : nullptr;
        const auto* actor = scene_.FindByPath("/Character");
        const auto& bones = inspection_ ? inspection_->Matrices() : locomotion_.JointMatrices();
        const SceneSkin pose{actor ? actor->Id() : InvalidNodeId, model_, bones,
            CharacterWorldMatrix(), controller_.Position(), "character_skinned"};
        lastFrame_ = renderer_.Render(scene_, view, &pose);
        if (lastFrame_.status == FrameStatus::Skipped && !options_.Offscreen())
            return true;
        if (!lastFrame_)
            error = lastFrame_.stage + ": " + lastFrame_.error;
        return static_cast<bool>(lastFrame_);
    }

#if defined(_WIN32)
    void DrawNightLights()
    {
        // Resolve only the authored /NightLight0..127 slots. Scene restores replace
        // components, and live edits can change the type or remove a slot entirely.
        constexpr std::string_view prefix = NightLightPrefix;
        std::array<LightComponent*, NightColumns * NightRows> lights{};
        for (SceneNode* node : scene_.Root().Children())
        {
            std::string_view name = node->Name();
            if (name.substr(0, prefix.size()) != prefix)
                continue;
            name.remove_prefix(prefix.size());
            if (name.empty() || (name.size() > 1 && name.front() == '0'))
                continue;
            unsigned index = 0;
            const char* end = name.data() + name.size();
            const auto parsed = std::from_chars(name.data(), end, index);
            if (parsed.ec == std::errc{} && parsed.ptr == end && index < lights.size())
                lights[index] = node->GetComponent<LightComponent>();
        }

        const auto toggle = [this, &lights](const char* label, LightType type) {
            int total = 0, enabled = 0;
            for (const auto* light : lights)
                if (light && light->lightType_ == type)
                {
                    ++total;
                    if (light->IsEnabled()) ++enabled;
                }
            if (!total)
            {
                ImGui::TextDisabled("%s  0/0", label);
                return;
            }
            bool allOn = enabled == total;
            ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, enabled > 0 && !allOn);
            const bool changed = ImGui::Checkbox(label, &allOn);
            ImGui::PopItemFlag();
            if (changed)
            {
                auto before = agentBridge_ ? agentBridge_->CaptureUndoState() : nlohmann::json();
                for (auto* light : lights)
                    if (light && light->lightType_ == type)
                        light->SetEnabled(allOn);
                if (agentBridge_)
                    agentBridge_->CommitExternalEdit(std::move(before), "ui.night_lights");
                enabled = allOn ? total : 0;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%d/%d", enabled, total);
        };
        toggle("Point lights", LightType::Point);
        ImGui::SameLine(184);
        toggle("Spotlights", LightType::Spot);
    }

    void DrawDeveloperControls()
    {
        if (!ImGui::TreeNode("Rendering and capture")) return;
        if (options_.renderer == RendererType::Vulkan)
        {
            ImGui::Text("Profile   %s", IsMobileRender() ? "Mobile Preview" : "Desktop");
            const bool compatible = options_.modelPath.empty() && options_.scenePath.empty() &&
                options_.assetLibraries.empty() && options_.animDir.empty() &&
                options_.terrainPreset.empty() && std::string_view(demo_.Mode().id) != "vfx";
            if (!compatible)
                ImGui::TextDisabled("Switch profiles from a shared, packaged demo.");
            else if (ImGui::Button(IsMobileRender() ? "Restart in Desktop" : "Restart in Mobile Preview"))
                ImGui::OpenPopup("Restart CharacterSample?");
            if (ImGui::BeginPopupModal("Restart CharacterSample?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::TextUnformatted("Reload the packaged demo and camera in a new process.\n"
                    "Unsaved edits and the current Agent connection will be lost.");
                if (ImGui::Button("Restart"))
                {
                    ImGui::CloseCurrentPopup();
                    try
                    {
                        const auto dir = GetExecutableDirectory();
                        if (!IsMobileRender()) CheckMobilePublication(dir / "mobile");
                        uint w = 0, h = 0;
                        GRenderDevice->GetFrameBufferSize(w, h);
                        std::wostringstream args;
                        args.precision(9);
                        args << L"--renderer vulkan --render-profile " << (IsMobileRender() ? L"desktop" : L"mobile")
                             << L" --demo " << fs::u8path(demo_.Mode().id).wstring() << L" --view " << demo_.view
                             << L" --width " << std::clamp(w, 64u, 4096u) << L" --height " << std::clamp(h, 64u, 4096u);
                        if (options_.renderDoc) args << L" --renderdoc";
                        const auto& cam = CameraComp();
                        if (cam.rigMode_ == CameraRigMode::Free)
                        {
                            const auto eye = cam.GetEye(), f = cam.GetForward();
                            args << L" --camera-pose " << eye.x << L' ' << eye.y << L' ' << eye.z
                                 << L' ' << f.x << L' ' << f.y << L' ' << f.z << L' ' << cam.fovDeg_;
                        }
                        if (RestartWithProfile(dir / "CharacterSample.exe", args.str(), demoError_))
                            PostQuitMessage(0);
                    }
                    catch (const std::exception& e) { demoError_ = e.what(); }
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
        RenderDocWin::DrawControls();
        ImGui::TreePop();
    }

    void DrawHud()
    {
        GA_PROFILE_SCOPE_CAT("CharacterSample::DrawHud", ProfileCategory::UI);
        ImGui::SetNextWindowPos(ImVec2(14.0f, 14.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowBgAlpha(0.87f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14, 12));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
        ImGui::Begin("CharacterSample", nullptr, ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings);
        ImGui::PopStyleVar(2);
        const float fps = smoothedMs_ > 0.01f ? 1000.0f / smoothedMs_ : 0.0f;
        ImGui::TextColored(ImVec4(0.46f, 0.85f, 0.9f, 1), "AURORA   /   SCENE DEMO");
        ImGui::SameLine(236);
        ImGui::TextDisabled("%s   %.0f FPS", IsMobileRender() ? "Mobile VK" : options_.BackendName(), fps);
        DrawDeveloperControls();
        ImGui::Separator();
        const auto load = [this](const DemoMode& mode) {
            demoError_.clear();
            LoadDemo(mode.id, demoError_);
        };
        constexpr float rowWidth = 360.0f;
        const float halfWidth = (rowWidth - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        ImGui::SetNextItemWidth(demo_.Group().modes.size() > 1 ? halfWidth : rowWidth);
        if (ImGui::BeginCombo("##Demo", demo_.Group().label))
        {
            for (const auto& group : DemoSession::Groups())
            {
                const bool selected = &group == &demo_.Group();
                if (ImGui::Selectable(group.label, selected) && !selected)
                    load(group.modes.front());
            }
            ImGui::EndCombo();
        }
        if (demo_.Group().modes.size() > 1)
        {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(halfWidth);
            if (ImGui::BeginCombo("##Mode", demo_.Mode().label))
            {
                for (const auto& mode : demo_.Group().modes)
                {
                    const bool selected = &mode == &demo_.Mode();
                    if (ImGui::Selectable(mode.label, selected) && !selected)
                        load(mode);
                }
                ImGui::EndCombo();
            }
        }
        const float reloadWidth = ImGui::CalcTextSize("Reload").x + 2 * ImGui::GetStyle().FramePadding.x;
        ImGui::SetNextItemWidth(rowWidth - ImGui::GetStyle().ItemSpacing.x - reloadWidth);
        if (ImGui::BeginCombo("##Camera", demo_.view ? demo_.views[demo_.view - 1].name.c_str() : "Follow"))
        {
            if (ImGui::Selectable("Follow", !demo_.view))
                SelectView(0);
            for (size_t i = 0; i < demo_.views.size(); ++i)
                if (ImGui::Selectable(demo_.views[i].name.c_str(), demo_.view == i + 1))
                    SelectView(i + 1);
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload"))
            load(demo_.Mode());
        if (demo_.Mode().layout == DemoLayout::Night)
            DrawNightLights();
        if (std::string_view(demo_.Mode().id) == "studio-reflections")
        {
            auto& pp = PostProcessComp();
            auto next = pp.reflections_;
            bool changed = ImGui::Checkbox("Planar", &next.planar);
            ImGui::SameLine();
            if (!UseMobileReflections()) changed |= ImGui::Checkbox("Screen space", &next.ssr);
            if (changed)
            {
                auto before = agentBridge_ ? agentBridge_->CaptureUndoState() : nlohmann::json();
                if (pp.ApplyPatch({{"reflections", {{"planar", next.planar}, {"ssr", next.ssr}}}},
                                  false, demoError_) && agentBridge_)
                    agentBridge_->CommitExternalEdit(std::move(before), "ui.reflections");
            }
        }
        if (demo_.IsOcean())
        {
            if (auto* ocean = scene_.FindFirstComponent<OceanComponent>(false))
            {
                int preset = ocean->preset_;
                ImGui::SetNextItemWidth(rowWidth);
                if (ImGui::Combo("##Sea state", &preset, "Light breeze\0Long swell\0Crossing seas\0Strong wind\0"))
                {
                    auto before = agentBridge_ ? agentBridge_->CaptureUndoState() : nlohmann::json();
                    if (ocean->ApplyPatch({{"preset", preset}}, false, demoError_) && agentBridge_)
                        agentBridge_->CommitExternalEdit(std::move(before), "ui.ocean_preset");
                }
            }
            ImGui::TextDisabled("1-4 views   0 orbit   RMB look   F1 hide");
            ImGui::TextDisabled("WASD fly   Shift fast   Wheel zoom   R reset");
            ImGui::Checkbox("Scene Inspector", &showInspector_);
            if (!demoError_.empty())
                ImGui::TextWrapped("%s", demoError_.c_str());
            ImGui::End();
            if (showInspector_)
                inspector_.DrawWindow("Scene Inspector", scene_, agentBridge_.get(), &showInspector_);
            return;
        }
        if (lastFrame_.recoverable)
            ImGui::TextWrapped("%s", lastFrame_.error.c_str());
        if (!demoError_.empty())
            ImGui::TextWrapped("%s", demoError_.c_str());
        const auto gait = inspection_ && inspection_->IsWalker() ? inspection_->WalkerState() : nlohmann::json{};
        const bool walkingBot = gait.is_object();
        const char* movement = LocomotionStateName(locomotion_.State());
        float speed = controller_.HorizontalSpeed();
        if (walkingBot)
        {
            speed = std::abs(gait.at("velocity").get<float>());
            const auto reason = gait.value("reason", "");
            if (reason == "no_ground" || reason == "foot_gap")
                movement = "Edge stop";
            else if (!reason.empty())
                movement = "Blocked";
            else
                movement = gait.at("stopped").get<bool>() ? "Standing" : "Patrol";
        }
        ImGui::Text("%s   %.1f m/s   |   %s%s%s", movement, speed,
            lastFrame_.rtShadow ? "RT shadows" : lastFrame_.shadowMap ? "Shadows" : "Unshadowed",
            lastFrame_.rtao ? " + RTAO" : "", lastFrame_.hiZ ? " + Hi-Z" : "");
        if (const auto& p = renderer_.Particles().Stats(); p.count)
            ImGui::Text("Particles   %u    %.2f s    %u steps", p.count, p.time, p.steps);
        if (inspection_)
            ImGui::TextColored(ImVec4(.98f, .78f, .35f, 1), "%s   |   Tab switch   E door   R reload",
                inspection_->IsWalker() ? "Walker" : "Human");
        ImGui::TextDisabled(walkingBot ? "W / S forward / back   A / D steer" :
            inspection_ ? "WASD move   Shift run   Space jump" : "WASD move   Shift run   Space jump   R reset");
        ImGui::TextDisabled(CameraComp().rigMode_ != CameraRigMode::Follow ?
            "Fixed camera   Select Follow to look around   F1 hide" :
            IsRelativeMouseMode() ? "Esc / Alt release mouse   F1 hide" :
            "RMB look   Wheel zoom   F1 hide");
        ImGui::Separator();
        ImGui::Checkbox("Scene Inspector", &showInspector_);
        ImGui::SameLine(184);
        ImGui::Checkbox("Telemetry", &showDetails_);
        if (showDetails_)
        {
            auto pos = controller_.Position();
            if (walkingBot)
            {
                const auto& root = gait.at("position");
                pos = Vector3f(root.at(0), root.at(1), root.at(2));
            }
            ImGui::Text("Position     %.2f   %.2f   %.2f", pos.x, pos.y, pos.z);
            if (walkingBot)
                ImGui::Text("Support      %d / 4 feet    Yaw %.1f deg", gait.at("support").get<int>(),
                    gait.at("yaw_deg").get<float>());
            else
                ImGui::Text("Slope        %.1f deg    %s", controller_.SlopeAngleDeg(),
                    controller_.IsSliding() ? "Sliding" : controller_.IsGrounded() ? "Grounded" : "Airborne");
            ImGui::Text("Camera       %.2f m   |   Frame %.2f ms", CameraComp().resolvedOrbitDistance_, smoothedMs_);
            ImGui::Text("Post         %s   %s", lastFrame_.hdr ? "HDR" : "Direct", lastFrame_.fxaa ? "FXAA" : "");
            if (!lastFrame_.shadowFallback.empty())
                ImGui::TextWrapped("Shadow fallback  %s", lastFrame_.shadowFallback.c_str());
        }
        if (proceduralGroundTex_ && EnvComp().infiniteGroundEnabled_)
        {
            auto& ground = EnvComp().ground_;
            bool useTex = ground.proceduralTexture != nullptr && ground.textureBlend > 0.01f;
            if (ImGui::Checkbox("Procedural Ground Tex", &useTex))
            {
                ground.proceduralTexture = useTex ? proceduralGroundTex_.get() : nullptr;
                ground.textureBlend = useTex ? 0.65f : 0.0f;
            }
        }
        ImGui::End();

        if (showInspector_)
            inspector_.DrawWindow("Scene Inspector", scene_, agentBridge_.get(), &showInspector_);
    }

    void SimulatePreviewPose(const std::string& pose)
    {
        controller_.Reset(Vector3f::ZERO, -Mathf::HALF_PI);
        locomotion_.Reset();
        auto& cam = CameraComp();
        cam.orbitYaw_ = cam.orbitGoalYaw_ = -Mathf::HALF_PI + 0.55f;
        cam.orbitPitch_ = cam.orbitGoalPitch_ = 0.24f;
        cam.orbitTarget_ = cam.orbitGoalTarget_ = controller_.Position() + Vector3f(0.0f, 0.0f, 1.25f);
        cam.SyncNodeFromRig();

        CharacterMoveInput move{};
        move.cameraForwardXY = cam.GetForwardXY();
        move.cameraRightXY = cam.GetRightXY();

        if (pose == "walk")
        {
            move.moveForward = 1.0f;
            for (int i = 0; i < 36; ++i)
                StepCharacterAndCamera(FixedDt, move);
        }
        else if (pose == "run")
        {
            move.moveForward = 1.0f;
            move.sprint = true;
            for (int i = 0; i < 40; ++i)
                StepCharacterAndCamera(FixedDt, move);
        }
        else if (pose == "jump")
        {
            move.moveForward = 1.0f;
            move.sprint = true;
            for (int i = 0; i < 20; ++i)
                StepCharacterAndCamera(FixedDt, move);
            move.jumpPressed = true;
            for (int i = 0; i < 16; ++i)
            {
                StepCharacterAndCamera(FixedDt, move);
                move.jumpPressed = false;
            }
        }
        else
        {
            for (int i = 0; i < 12; ++i)
                StepCharacterAndCamera(FixedDt, move);
        }
    }

    bool RunSmokeChecks()
    {
        if (demo_.IsOcean())
        {
            if (!scene_.FindFirstComponent<OceanComponent>() || EnvComp().infiniteGroundEnabled_)
                return Fail("Smoke failed: missing ocean or visible ground.");
            if (!CheckSmokeFrame())
                return false;
            std::cout << options_.BackendName() << " CharacterSample ocean smoke passed\n";
            return true;
        }
        if (!inspection_)
            return CheckLocomotion();

        // The baseline sprint and jump course crosses the wall of the cargo box here.
        std::string error;
        inspection_->ToggleDoor(error);
        if (!error.empty())
            return Fail(error);
        inspection_->SwitchActor();
        CharacterMoveInput move{};
        move.moveForward = 1;
        for (int i = 0; i < 40; ++i)
            StepCharacterAndCamera(FixedDt, move);
        const auto gait = inspection_->WalkerState();
        if (!gait.is_object() || !gait.value("grounded", false) || gait.value("velocity", 0.f) < .1f)
            return Fail("Smoke failed: patrol unit did not walk.");
        if (!CheckSmokeFrame())
            return false;
        std::cout << options_.BackendName() << " CharacterSample inspection smoke passed\n";
        return true;
    }

    bool CheckLocomotion()
    {
        ResetCharacterState();
        auto& cam = CameraComp();

        CharacterMoveInput idleInput{};
        idleInput.cameraForwardXY = cam.GetForwardXY();
        idleInput.cameraRightXY = cam.GetRightXY();
        for (int i = 0; i < 12; ++i)
            StepCharacterAndCamera(FixedDt, idleInput);

        CharacterMoveInput walkInput = idleInput;
        walkInput.moveForward = 1.0f;
        for (int i = 0; i < 35; ++i)
            StepCharacterAndCamera(FixedDt, walkInput);
        const float walkDist = Vector3f(controller_.Position().x, controller_.Position().y, 0.0f).Length();
        if (walkDist < 0.8f || locomotion_.State() != LocomotionState::Walk)
            return Fail("Smoke failed: walk state or displacement invalid.");

        CharacterMoveInput runInput = walkInput;
        runInput.sprint = true;
        for (int i = 0; i < 40; ++i)
            StepCharacterAndCamera(FixedDt, runInput);
        const float runDist = Vector3f(controller_.Position().x, controller_.Position().y, 0.0f).Length();
        if (runDist <= walkDist + 1.5f || locomotion_.State() != LocomotionState::Run)
            return Fail("Smoke failed: run state or displacement invalid.");

        CharacterMoveInput jumpInput = runInput;
        jumpInput.jumpPressed = true;
        float maxZ = 0.0f;
        bool sawAirborne = false;
        for (int i = 0; i < 65; ++i)
        {
            StepCharacterAndCamera(FixedDt, jumpInput);
            jumpInput.jumpPressed = false;
            maxZ = (std::max)(maxZ, controller_.Position().z);
            if (!controller_.IsGrounded())
                sawAirborne = true;
        }
        if (!sawAirborne || maxZ < 0.6f || !controller_.IsGrounded() || controller_.Position().z > 0.001f)
            return Fail("Smoke failed: jump trajectory or landing invalid.");

        if (!CheckSmokeFrame())
            return false;
        std::cout << options_.BackendName() << " CharacterSample smoke passed: walkDist="
                  << walkDist << "m, runDist=" << runDist << "m, maxJumpZ=" << maxZ
                  << "m, clips=" << allClips_.size() << '\n';
        return true;
    }

    bool CheckSmokeFrame()
    {
        for (const auto& mat : inspection_ ? inspection_->Matrices() : locomotion_.JointMatrices())
        {
            for (float v : mat.m)
            {
                if (!std::isfinite(v))
                    return Fail("Smoke failed: non-finite joint matrix.");
            }
        }

        std::string err;
        if (!DrawFrame(err) || !GRenderDevice->FinishFrame())
            return Fail(err.empty() ? "Smoke render failed." : err);

        FramePixels pixels;
        if (!ReadRenderFrame(pixels) || pixels.rgba.empty())
            return Fail("Smoke failed to read rendered frame.");

        std::size_t nonBlack = 0;
        for (std::size_t i = 0; i < pixels.rgba.size(); i += 4)
        {
            if (pixels.rgba[i] > 8 || pixels.rgba[i + 1] > 8 || pixels.rgba[i + 2] > 8)
                ++nonBlack;
        }
        if (nonBlack < pixels.rgba.size() / 16)
            return Fail("Smoke failed: rendered image appears blank.");

        return true;
    }

#endif
    Options options_;
    Scene scene_;
    DemoSession demo_;
    double oceanEpoch_ = 0;
    fs::path demoDir_;
    nlohmann::json baseline_;
    std::string demoError_;
    AgentServer* agentServer_ = nullptr;
    std::unique_ptr<SceneAgentBridge> agentBridge_;
    ScopedCheckpointProvider characterCheckpoint_;
    SceneInspectorUi inspector_;

    InputState input_;
    SceneRenderer renderer_;
    SceneRuntime runtime_{scene_, renderer_};
    CharacterController controller_;
    CharacterLocomotion locomotion_;
    std::unique_ptr<InspectionSession> inspection_;

    std::unique_ptr<IShaderAssetLibrary> assets_;
    FrameResult lastFrame_;
    ProfilerOverlay profilerOverlay_;
    SkinnedModel model_;
    std::vector<Animation::NamedAnimationClip> allClips_;

#if defined(GA_PLATFORM_ANDROID)
    MobileControls controls_;
#else
    SceneGeneration generation_;
    nlohmann::json hostFiles_ = nlohmann::json::array();
    DemoSession stagedDemo_;
    double stagedOceanTime_ = 0;
    std::shared_ptr<Scene> staged_;
    uint64_t loadId_ = 0, loadDevice_ = 0;
    bool gpuReady_ = false;
    std::string loadingError_;
    float smoothedMs_ = 16.67f;
    std::unique_ptr<TextureGenerator> textureGen_;
    std::shared_ptr<Texture> proceduralGroundTex_;
    bool showHud_ = true;
    bool showOceanHud_ = false;
    bool showInspector_ = false;
    bool showDetails_ = false;
#endif
    fs::path loadedModelPath_;
    std::string lastError_;
};

#if defined(_WIN32)
class CharacterSampleApp final : public Application, public CharacterGame
{
public:
    explicit CharacterSampleApp(const Options& options) : Application("CharacterSample"), CharacterGame(options) {}
    void OnConfigureStartup() override { ConfigureStartup(); }
    bool OnInitApp() override { return Initialize(); }
    void OnShutdownApp() override { Shutdown(); }
    bool NeedsResourceFrame() const override { return Loading(); }
    void OnResourceFrame() override { ResourceFrame(); }
    void OnUpdate(float dt) override { Update(dt); }
    void OnRender() override { RenderDesktop(); }
};

unsigned ParseUnsigned(const std::wstring& value, unsigned low, unsigned high)
{
    size_t read = 0;
    const auto num = std::stoull(value, &read);
    if (read != value.size() || num < low || num > high)
        throw std::runtime_error("Invalid numeric command line argument.");
    return static_cast<unsigned>(num);
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try
    {
        RegisterEngineCVars();
        Options options;
        RenderProfile profile = RenderProfile::Desktop;
        bool widthSet = false, heightSet = false;
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];
            const auto nextValue = [&]() {
                if (++i >= argc)
                    throw std::runtime_error("Missing value for command line argument.");
                return std::wstring(argv[i]);
            };
            if (arg == L"--renderer")
            {
                const auto v = nextValue();
                if (v != L"dx11" && v != L"vulkan")
                    throw std::runtime_error("Expected --renderer dx11|vulkan.");
                options.renderer = v == L"vulkan" ? RendererType::Vulkan : RendererType::DirectX11;
            }
            else if (arg == L"--scene")
                options.scenePath = fs::absolute(nextValue());
            else if (arg == L"--demo")
            {
                options.demo = fs::path(nextValue()).u8string();
            }
            else if (arg == L"--render-profile")
            {
                const auto value = nextValue();
                if (value != L"desktop" && value != L"mobile")
                    throw std::runtime_error("Expected --render-profile desktop|mobile.");
                profile = value == L"mobile" ? RenderProfile::Mobile : RenderProfile::Desktop;
            }
            else if (arg == L"--renderdoc")
                options.renderDoc = true;
            else if (arg == L"--view")
                options.initialView = ParseUnsigned(nextValue(), 0, 4096);
            else if (arg == L"--camera-pose")
            {
                auto& pose = options.initialCamera.emplace();
                for (auto& v : pose)
                {
                    const auto argValue = nextValue();
                    size_t read = 0;
                    v = std::stof(argValue, &read);
                    if (read != argValue.size() || !std::isfinite(v) || std::abs(v) > 1e7f)
                        throw std::runtime_error("Invalid --camera-pose.");
                }
            }
            else if (arg == L"--model")
                options.modelPath = fs::absolute(nextValue());
            else if (arg == L"--anim-dir")
                options.animDir = fs::absolute(nextValue());
            else if (arg == L"--width")
            {
                widthSet = true;
                options.width = ParseUnsigned(nextValue(), 64, 4096);
            }
            else if (arg == L"--height")
            {
                heightSet = true;
                options.height = ParseUnsigned(nextValue(), 64, 4096);
            }
            else if (arg == L"--smoke")
                options.smoke = true;
            else if (arg == L"--png")
                options.pngPath = fs::absolute(nextValue());
            else if (arg == L"--pose")
                options.previewPose = fs::path(nextValue()).u8string();
            else if (arg == L"--terrain-preset")
                options.terrainPreset = fs::path(nextValue()).u8string();
            else if (arg == L"--viz")
            {
                const std::string token = fs::path(nextValue()).u8string();
                RenderVisualizationMode mode{};
                if (!ParseRenderVisualizationMode(token, mode))
                    throw std::runtime_error("Invalid --viz mode.");
                options.vizOverride = mode;
            }
            else if (arg == L"--rtao")
            {
                const auto v = nextValue();
                if (v == L"on" || v == L"1" || v == L"true") options.rtaoOverride = true;
                else if (v == L"off" || v == L"0" || v == L"false") options.rtaoOverride = false;
                else throw std::runtime_error("Expected --rtao on|off.");
            }
            else if (arg == L"--shadow")
            {
                const auto v = nextValue();
                if (v == L"off" || v == L"0" || v == L"none") options.shadowOverride = SceneShadowMode::Off;
                else if (v == L"shadowmap" || v == L"map" || v == L"sm") options.shadowOverride = SceneShadowMode::ShadowMap;
                else if (v == L"rt" || v == L"raytraced" || v == L"ray-traced") options.shadowOverride = SceneShadowMode::RayTraced;
                else throw std::runtime_error("Expected --shadow off|shadowmap|rt.");
            }
            else if (arg == L"--agent-pipe" || arg == L"--ipc-pipe")
                options.agentPipe = nextValue();
            else if (arg == L"--asset-library")
                options.assetLibraries.push_back(fs::absolute(nextValue()));
            else if (arg == L"--agent-mode")
            {
                const auto v = nextValue();
                if (v == L"readonly") options.agentReadOnly = true;
                else if (v == L"dev") options.agentReadOnly = false;
                else throw std::runtime_error("Expected --agent-mode readonly|dev.");
            }
            else if (arg == L"--no-vsync")
                options.noVSync = true;
            else if (arg == L"--headless")
                options.headless = true;
            else if (arg == L"--help")
            {
                std::cout << "CharacterSample --renderer dx11|vulkan [--model FILE.glb] [--anim-dir DIR]\n"
                             "  [--render-profile desktop|mobile] [--renderdoc] [--demo ID] [--view INDEX]\n"
                             "  [--camera-pose eyeX eyeY eyeZ dirX dirY dirZ fov]\n";
                for (const auto& group : DemoSession::Groups())
                {
                    std::cout << "    " << group.label << ":";
                    for (const auto& mode : group.modes)
                        std::cout << " " << mode.id;
                    std::cout << '\n';
                }
                std::cout << "  Default: station for interactive use, baseline for automation and custom rigs.\n"
                             "  [--width W --height H] [--smoke] [--pose idle|walk|run|jump] [--png FILE]\n"
                             "  [--scene FILE] (saved scene, mutually exclusive with --demo)\n"
                             "  [--terrain-preset flat|nordic_hills|alpine_ridge|canyon|plateau]\n"
                             "  [--viz MODE] [--rtao on|off] [--shadow off|shadowmap|rt]\n"
                             "  [--asset-library DIR] (repeatable)\n"
                             "  [--agent-pipe NAME] [--agent-mode readonly|dev] [--headless] [--no-vsync]\n";
                return EXIT_SUCCESS;
            }
            else
            {
                throw std::runtime_error("Unknown command line argument. Use --help.");
            }
        }

        // Preserve existing capture, scripted and custom-character launch contracts.
        if (!SetRenderProfile(profile)) throw std::runtime_error("Render profile already locked.");
        if (!options.demo.empty() && !DemoSession::Find(options.demo))
            throw std::runtime_error("Demo unavailable for selected render profile: " + options.demo);
        if (IsMobileRender())
        {
#if !defined(USE_VULKAN)
            throw std::runtime_error("Mobile Preview requires a Windows Vulkan build.");
#endif
            if (options.renderer != RendererType::Vulkan)
                throw std::runtime_error("Mobile Preview requires --renderer vulkan.");
            if (!options.modelPath.empty() || !options.animDir.empty() || !options.scenePath.empty() ||
                !options.assetLibraries.empty() || !options.terrainPreset.empty())
                throw std::runtime_error("Mobile Preview uses the Android publication. Select a packaged --demo.");
            if (options.rtaoOverride.value_or(false) || options.shadowOverride == SceneShadowMode::RayTraced)
                throw std::runtime_error("Hardware ray tracing is unavailable in Mobile Preview.");
            const auto root = GetExecutableDirectory() / "mobile";
            options.publication = CheckMobilePublication(root);
            options.assetsDir = root / "assets";
            // Match AndroidCharacterApp: apply once, before creating the device or the default scene.
            const auto report = LoadCVarConfig(options.assetsDir / "mobile.cfg");
            if (report.status != CVarConfigStatus::Ok)
                throw std::runtime_error("Cannot load mobile.cfg: " + report.error);
            for (const auto& issue : report.diagnostics)
                std::cerr << "mobile.cfg line " << issue.line << ": skipped " << issue.name << '\n';
            options.publication["applied"] = report.applied;
            options.publication["skipped"] = report.diagnostics.size();
            if (!widthSet && !heightSet)
            {
                options.width = 1920;
                options.height = 1080;
            }
        }
        if (!options.scenePath.empty())
        {
            if (!options.demo.empty() || !options.terrainPreset.empty() || options.smoke || !options.previewPose.empty())
                throw std::runtime_error("--scene cannot be combined with --demo, --terrain-preset, --smoke or --pose.");
            options.demo = "baseline";
        }
        if (options.demo.empty())
        {
            const bool interactive = !options.Offscreen() && !options.headless && options.agentPipe.empty() &&
                options.terrainPreset.empty() && options.modelPath.empty() && options.animDir.empty();
            options.demo = interactive ? "station" : "baseline";
        }
        if (options.demo != "baseline" && !options.terrainPreset.empty())
            throw std::runtime_error("--terrain-preset can only be used with the baseline demo.");
        if (!IsMobileRender()) AssetCatalog::Global().MountFromEnvironment();
        for (const auto& libDir : options.assetLibraries)
        {
            std::string mountErr;
            if (!AssetCatalog::Global().MountLibrary(libDir, mountErr))
                throw std::runtime_error("Failed to mount --asset-library '" + libDir.u8string() + "': " + mountErr);
        }

        AgentServer agentServer;
        AgentPipeOptions agentPipe;
        CharacterSampleApp app(options);
        WindowsApplicationOptions window;
        window.title = IsMobileRender() ? L"AuroraEngine CharacterSample - Mobile Preview" : L"AuroraEngine CharacterSample";
        window.renderDoc = options.renderDoc;
        window.width = static_cast<int>(options.width);
        window.height = static_cast<int>(options.height);
        window.rendererOverride = options.renderer;
        window.headless = options.headless;
        if (options.Offscreen())
        {
            window.captureFrame = [&] { return app.RunOffscreen(); };
        }
        else if (!options.agentPipe.empty())
        {
            agentServer.SetMode(options.agentReadOnly ? AgentMode::ReadOnly : AgentMode::Dev);
            app.AttachAgent(agentServer);
            agentPipe.name = options.agentPipe;
            agentPipe.server = &agentServer;
            window.agentPipe = &agentPipe;
        }
        return RunWindowsApplication("", window);
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
#else
std::unique_ptr<CharacterGame> game;
nlohmann::json savedSession;
} // namespace

namespace CharacterSample
{
bool Start(const std::filesystem::path& assetsDir, const std::string& demo, Aurora::AgentServer* agent,
    std::string& error)
{
    if (game)
    {
        error = "CharacterSample already running.";
        return false;
    }
    Options options;
    options.assetsDir = assetsDir;
    options.demo = savedSession.is_object() ? "baseline" : (demo.empty() ? "station" : demo);
    try
    {
        game = std::make_unique<CharacterGame>(options);
        if (agent) game->AttachAgent(*agent);
        if (game->Initialize())
        {
            if (!savedSession.is_object() || game->ResumeSession(savedSession, error))
            {
                savedSession = nullptr;
                return true;
            }
        }
        else
            error = game->LastError();
    }
    catch (const std::exception& e)
    {
        error = e.what();
    }
    if (game) game->Shutdown();
    game.reset();
    return false;
}

void Stop(bool keepSession)
{
    if (!keepSession) savedSession = nullptr;
    if (!game) return;
    if (keepSession)
    {
        try
        {
            savedSession = game->SaveSession();
        }
        catch (const std::exception& e)
        {
            if (Aurora::GLog) Aurora::GLog->Warning("Could not preserve CharacterSample state: %s", e.what());
        }
    }
    game->Shutdown();
    game.reset();
}

void Touch(const Aurora::TouchEvent& event)
{
    if (game) game->Touch(event);
}

void CancelTouches()
{
    if (game) game->CancelTouches();
}

void Update(float dt)
{
    if (game) game->Update(dt);
}

bool Render(bool includeUi, std::string& error)
{
    if (game) return game->Render(includeUi, error);
    error = "CharacterSample not initialized.";
    return false;
}
} // namespace CharacterSample
#endif
