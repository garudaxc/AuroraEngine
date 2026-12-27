#include "CharacterController.h"
#include "CharacterLocomotion.h"

#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CheckpointRegistry.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Core/Reflection.h"
#include "Physics/CameraCollision.h"
#include "Physics/PhysicsWorld.h"
#include "PlatformWin.h"
#include "Render/AtmosphereFog.h"
#include "Render/DirectionalShadow.h"
#include "Render/SceneDiagnostics.h"
#include "Render/FrameReadback.h"
#include "Render/Gui.h"
#include "Render/HdrScene.h"
#include "Render/HiZPass.h"
#include "Render/InfiniteGround.h"
#include "Render/PostProcess.h"
#include "Render/ProfilerOverlay.h"
#include "Render/RayTracing.h"
#include "Render/RenderVisualization.h"
#include "Render/RtaoPass.h"
#include "Render/RtShadowPass.h"
#include "Render/SceneDynamicRenderer.h"
#include "Render/SceneInspectorUi.h"
#include "Render/SceneRenderExtractor.h"
#include "Render/SkinnedModel.h"
#include "Render/SkinningPass.h"
#include "Render/StudioEnvironment.h"
#include "Render/TerrainRenderer.h"
#include "Render/TextureGen/TextureGraph.h"
#include "Resource/AssetCatalog.h"
#include "Resource/FbxAnimationLoader.h"
#include "Resource/GltfSceneLoader.h"
#include "Scene/InputState.h"
#include "Scene/Scene.h"
#include "Scene/SceneAgentBridge.h"
#include "Scene/SceneComponents.h"
#include "Scene/TerrainComponent.h"
#include "Shader/ShaderAsset.h"
#include "Shader/ShaderProgram.h"
#include "System/Platform.h"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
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
                nlohmann::json{{"type", "object"}, {"properties", nlohmann::json::object()}},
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
    fs::path modelPath;
    fs::path animDir;
    fs::path pngPath;
    std::string previewPose;
    std::string terrainPreset;
    std::optional<RenderVisualizationMode> vizOverride;
    std::optional<bool> rtaoOverride;
    std::optional<SceneShadowMode> shadowOverride;
    std::wstring agentPipe;
    std::vector<fs::path> assetLibraries;
    bool headless = false;
    bool agentReadOnly = false;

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

class CharacterSampleApp final : public Application
{
public:
    explicit CharacterSampleApp(const Options& options)
        : Application("CharacterSample"), options_(options)
    {
        RegisterSceneComponent<CharacterControllerComponent>();
        BuildDefaultScene();
    }

    void OnConfigureStartup() override
    {
        if (std::getenv("GA_TEST_VK_VALIDATION"))
            GetCommandSystem().SetCVarText("r.Vulkan.ValidationLayer", "true", CVarSource::Code);
    }

    bool OnInitApp() override
    {
        try
        {
            const fs::path exeDir = GetExecutableDirectory();
            const bool vk = options_.renderer == RendererType::Vulkan;

            std::string error;
            const fs::path packPath = ResolveFirstExisting({
                exeDir / (vk ? "fbxviewer.vulkan.shaderpack" : "fbxviewer.shaderpack"),
                exeDir.parent_path() / (vk ? "fbxviewer.vulkan.shaderpack" : "fbxviewer.shaderpack"),
            });
            const fs::path shaderRoot = packPath.empty()
                ? ResolveFirstExisting({
                    vk ? (exeDir / "fbxviewer.vulkan") : fs::path{},
                    fs::current_path() / "dev/data/shader/dx11",
                    exeDir / "../../dev/data/shader/dx11",
                })
                : fs::path{};

            assets_ = OpenShaderAssets(shaderRoot, packPath, error);
            if (!assets_)
                return Fail(error.empty() ? "Could not open shader assets." : error);

            if (!RebuildEnvironment(error))
                return Fail(error);

            if (!hdrScene_.Create(*assets_, environment_.Radiance(), error))
                return Fail(error);

            skinningShader_ = assets_->Load(SkinningPass::ShaderId, error);
            shadowCasterShader_ = assets_->Load(DirectionalShadowPass::CasterShaderId, error);
            std::string instShadowErr;
            instancedShadowCasterShader_ = assets_->Load(DirectionalShadowPass::InstancedCasterShaderId, instShadowErr);
            pbrShader_ = assets_->Load("forward-pbr", error);
            if (!skinningShader_ || !shadowCasterShader_ || !pbrShader_)
                return Fail(error.empty() ? "Required character shaders are missing." : error);

            if (!groundPass_.Create(*assets_, environment_, error))
                return Fail(error);

            if (!CreateCharacterProgram(error))
                return Fail(error);

            std::string dynErr;
            if (!dynamicRenderer_.Initialize(*assets_, dynErr) && GLog)
                GLog->Warning("CharacterSample SceneDynamicRenderer unavailable: %s", dynErr.c_str());

            std::string terrErr;
            if (!terrainRenderer_.Initialize(*assets_, terrErr) && GLog)
                GLog->Warning("CharacterSample TerrainRenderer unavailable: %s", terrErr.c_str());

            std::string hizErr;
            if (!hiZPass_.Initialize(*assets_, hizErr) && GLog)
                GLog->Info("CharacterSample HiZPass unavailable: %s", hizErr.c_str());

            postProcess_.Create(*assets_, error);

            if (!LoadCharacterAndAnimations(exeDir, error))
                return Fail(error);

            auto& pp = PostProcessComp();
            if (options_.vizOverride)
            {
                pp.visualizationMode_ = *options_.vizOverride;
                SetRenderVisualizationCVar(pp.visualizationMode_);
            }
            if (options_.rtaoOverride)
                pp.rtao_.enabled = *options_.rtaoOverride;

            if (GRenderDevice && GRenderDevice->SupportsRayTracing())
                TryInitRayTracing();

            const bool rtAvailable = GRenderDevice && GRenderDevice->SupportsRayTracing() && sceneTlas_ != nullptr;
            if (options_.shadowOverride)
                pp.shadowMode_ = *options_.shadowOverride;
            else
                pp.shadowMode_ = rtAvailable ? SceneShadowMode::RayTraced : SceneShadowMode::ShadowMap;

            TryInitProceduralGround(exeDir);

            PhysicsWorldConfig physCfg;
            physCfg.deterministicSingleThread = options_.Offscreen() || options_.headless;
            physicsWorld_.Initialize(physCfg);
            SyncPhysicsFromScene();
            controller_.AttachPhysics(&physicsWorld_);

            ResetCharacterState();

            if (!options_.Offscreen())
            {
                input_.Attach(GEventDisPatcher);
                if (!EnableGui(CPlatform::MainScreen))
                    return Fail("Failed to initialize GUI.");
            }
            return true;
        }
        catch (const std::exception& e)
        {
            return Fail(e.what());
        }
    }

    void OnShutdownApp() override
    {
        characterCheckpoint_.Reset();
        agentBridge_.reset();
        SetRelativeMouseMode(false);
        input_.Detach();
        controller_.DetachPhysics();
        physicsWorld_.Shutdown();
        terrainRenderer_.Reset();
        hiZPass_.Reset();
        dynamicRenderer_.Reset();
        sceneTlas_.reset();
        charBlas_.reset();
        groundBlas_.reset();
        gbufferProgram_.reset();
        groundGBufferProgram_.reset();
        rtaoPass_.Reset();
        rtShadowPass_.Reset();
        proceduralGroundTex_.reset();
        textureGen_.reset();
        model_.Reset();
        groundPass_.Reset();
        skinningPass_.Reset();
        shadowPass_.Reset();
        postProcess_.Reset();
        hdrScene_.Reset();
        environment_.Reset();
        pbrProgram_.reset();
        skinningShader_.reset();
        shadowCasterShader_.reset();
        instancedShadowCasterShader_.reset();
        pbrShader_.reset();
        assets_.reset();
    }

    void OnUpdate(float dt) override
    {
        if (options_.Offscreen())
            return;

        const float clampedDt = std::clamp(dt, 0.0f, 0.05f);
        if (clampedDt > 0.0f)
            smoothedMs_ = smoothedMs_ * 0.92f + clampedDt * 1000.0f * 0.08f;

        PullComponentOverrides();
        const CharacterMoveInput move = HandleInteractiveInput();
        auto& cam = CameraComp();
        const float targetFovDeg = (Mathf::PI / 3.0f + (controller_.HorizontalSpeed() > 3.5f ? 0.08f : 0.0f)) *
            (180.0f / Mathf::PI);
        cam.fovDeg_ += (targetFovDeg - cam.fovDeg_) * (1.0f - std::exp(-8.0f * clampedDt));
        StepCharacterAndCamera(clampedDt, move);
        input_.BeginNextFrame();
    }

    void OnRender() override
    {
        if (options_.Offscreen())
            return;

        GuiNewFrame();
        if (showHud_)
            DrawHud();
        uint viewW = 0, viewH = 0;
        GRenderDevice->GetFrameBufferSize(viewW, viewH);
        profilerOverlay_.Draw({0.0f, 0.0f, static_cast<float>(viewW), static_cast<float>(viewH), 1.0f});
        std::string error;
        if (!DrawFrame(error))
        {
            Fail(error);
            PostQuitMessage(EXIT_FAILURE);
        }
    }

    bool RunOffscreen()
    {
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

    void AttachAgent(AgentServer& server)
    {
        SceneAgentHooks hooks;
        hooks.onSceneRestored = [this](Scene&) {
            BindCharacterCallbacks();
            // Runtime mesh metadata is deliberately not restored by the scene loader.
            UpdateCharacterMeshStats();
            SyncPhysicsFromScene();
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
            if (physicsWorld_.IsInitialized())
                ApplyCameraCollisionToComponent(physicsWorld_, CameraComp(), 0.0f, true);
            input_.ClearAll();
        };
        hooks.onSceneMutated = [this](std::string_view) {
            SetRenderVisualizationCVar(PostProcessComp().visualizationMode_);
        };
        hooks.onSurfaceTool = [this](const nlohmann::json& request, nlohmann::json& result, std::string& error) {
            return dynamicRenderer_.SurfaceTool(request, result, error);
        };
        hooks.onPreviewTexture = [this](const nlohmann::json& request, nlohmann::json& result, std::string& error) {
            return dynamicRenderer_.PreviewTexture(request, result, error);
        };
        hooks.onBakeProceduralTextures = [this](const MeshGen::ProceduralMaterialSet& mats,
            std::unordered_map<std::string, MeshGen::BakedMaterialImages>& outImages,
            std::string& error) {
            return dynamicRenderer_.BakeProceduralMaterialImages(mats, outImages, error);
        };
        hooks.onGetTerrainField = [this](NodeId nodeId) -> std::shared_ptr<const TerrainCpuField> {
            return CurrentTerrainField(nodeId);
        };
        hooks.onPrepareTerrainEdit = [this](TerrainComponent& candidate, const Vector3f& origin,
            std::shared_ptr<const TerrainCpuField>& field, SceneAgentHooks::CommitTerrainEdit& commit,
            std::string& error) {
            return terrainRenderer_.PrepareEdit(candidate, origin, field, commit, error);
        };
        hooks.onFlushTerrain = [this](bool syncAll, std::string& error) -> bool {
            if (!terrainRenderer_.IsInitialized())
                return true;
            uint width = 0, height = 0;
            if (GRenderDevice)
                GRenderDevice->GetFrameBufferSize(width, height);
            const float aspect = (width > 0 && height > 0)
                ? static_cast<float>(width) / static_cast<float>(height)
                : (16.0f / 9.0f);
            ExtractedRenderScene extracted = ExtractRenderScene(scene_, aspect);
            if (!terrainRenderer_.Prepare(extracted, syncAll, error))
                return false;
            return !syncAll || terrainRenderer_.FlushAll(error);
        };
        hooks.onGetPhysicsWorld = [this]() -> PhysicsWorld* {
            return physicsWorld_.IsInitialized() ? &physicsWorld_ : nullptr;
        };
        hooks.onSyncPhysics = [this](std::string& error) -> bool {
            return SyncPhysicsFromScene(error);
        };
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

        characterCheckpoint_ = ScopedCheckpointProvider(CheckpointRegistry::Get(), "character_physics",
            CheckpointProvider{
                [this]() -> nlohmann::json {
                    const auto cs = controller_.CaptureState();
                    return nlohmann::json{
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
                },
                [this](const nlohmann::json& data, std::string& error) -> bool {
                    if (!data.is_object())
                        return true;
                    if (!SyncPhysicsFromScene(error))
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
                    auto& cam = CameraComp();
                    cam.resolvedOrbitDistance_ = data.value("resolved_orbit_distance", cam.orbitDistance_);
                    ApplyCameraCollisionToComponent(physicsWorld_, cam, 0.0f, false);
                    PushCharacterToScene();
                    return true;
                },
                CheckpointProvider::Phase::Dependent,
            });
        if (SceneNode* n = scene_.FindByPath("/Character"))
            inspector_.SelectNode(n->Id());
    }

private:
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

    LightComponent& SunComp()
    {
        if (SceneNode* n = scene_.FindByPath("/SunLight"))
            if (auto* l = n->GetComponent<LightComponent>())
                return *l;
        if (auto* l = scene_.FindFirstComponent<LightComponent>(false))
            return *l;
        SceneNode& n = scene_.CreateNode("SunLight", &scene_.Root(), SceneNodeFlags::Locked);
        return n.AddComponent<LightComponent>();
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

    std::shared_ptr<const TerrainCpuField> CurrentTerrainField(NodeId id) const
    {
        const auto* node = scene_.FindById(id);
        return node && terrainRenderer_.IsInitialized() ? terrainRenderer_.GetCpuField(*node) : nullptr;
    }

    bool SyncPhysicsFromScene(std::string& error)
    {
        if (!physicsWorld_.IsInitialized())
            return true;
        return physicsWorld_.SyncFromScene(scene_, [this](NodeId id) { return CurrentTerrainField(id); }, &error);
    }

    bool SyncPhysicsFromScene()
    {
        std::string physErr;
        const bool synced = SyncPhysicsFromScene(physErr);
        if (!synced && !physErr.empty() && GLog)
            GLog->Warning("CharacterSample PhysicsWorld sync warning: %s", physErr.c_str());
        return synced;
    }

    void ResetCharacterState()
    {
        auto* cc = CharComp();
        if (cc)
        {
            cc->resetRequested_ = false;
            cc->positionDirty_ = false;
        }
        SyncPhysicsFromScene();
        Vector3f spawnPos = Vector3f::ZERO;
        float terrainZ = 0.0f;
        if (physicsWorld_.IsInitialized() && physicsWorld_.SampleTerrainHeight(0.0f, 0.0f, terrainZ))
            spawnPos.z = terrainZ;
        const float anchor = cc ? cc->targetAnchorHeight_ : 1.25f;
        controller_.Reset(spawnPos, -Mathf::HALF_PI);
        locomotion_.Reset();
        auto& cam = CameraComp();
        cam.orbitYaw_ = cam.orbitGoalYaw_ = -Mathf::HALF_PI;
        cam.orbitPitch_ = cam.orbitGoalPitch_ = 0.28f;
        cam.orbitDistance_ = cam.orbitTargetDistance_ = 4.4f;
        cam.orbitTarget_ = cam.orbitGoalTarget_ = controller_.Position() + Vector3f(0.0f, 0.0f, anchor);
        cam.SyncNodeFromRig();
        if (physicsWorld_.IsInitialized())
            ApplyCameraCollisionToComponent(physicsWorld_, cam, 0.0f, true);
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

    static bool Fail(const std::string& message)
    {
        std::cerr << message << '\n';
        if (GLog)
            GLog->Error("%s", message.c_str());
        return false;
    }

    bool RebuildEnvironment(std::string& error)
    {
        auto& env = EnvComp();
        EnvironmentSettings settings = env.settings_;
        settings.sunDirection = SunComp().DirectionToLight();
        if (settings.sunDirection.LengthSQ() > 1e-6f)
            settings.sunDirection.Normalize();
        if (!environment_.Create(settings, error))
            return false;
        env.ConsumeEnvironmentDirty();
        if (hdrScene_)
        {
            hdrScene_.Reset();
            if (!hdrScene_.Create(*assets_, environment_.Radiance(), error))
                return false;
        }
        if (groundPass_)
        {
            groundPass_.Reset();
            if (!groundPass_.Create(*assets_, environment_, error))
                return false;
        }
        if (pbrShader_)
        {
            if (!CreateCharacterProgram(error))
                return false;
        }
        return true;
    }

    bool CreateCharacterProgram(std::string& error)
    {
        auto prog = std::make_unique<ShaderProgram>();
        if (!prog->Create(pbrShader_, error))
            return false;

        CVertexFactory vf;
        vf.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
        vf.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_NORMAL, 0});
        vf.AddVertexLayout({Vertex::TYPE_FLOAT4, Vertex::USAGE_TANGENT, 0});
        vf.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0});
        vf.mStride = sizeof(GltfVertexData);
        if (!prog->Prepare(vf))
        {
            error = "Character forward-pbr shader layout mismatch.";
            return false;
        }

        charView_ = prog->MakeParameters(ShaderScope::View);
        charMaterial_ = prog->MakeParameters(ShaderScope::Material);
        charObject_ = prog->MakeParameters(ShaderScope::Draw);
        if (!environment_.BindLighting(*prog, charView_, charMaterial_, error))
            return false;

        pViewProj_ = prog->Find(ShaderScope::View, "ViewProjection");
        pLightDir_ = prog->Find(ShaderScope::View, "LightDirection");
        pLightInt_ = prog->Find(ShaderScope::View, "LightIntensity");
        pLightCol_ = prog->Find(ShaderScope::View, "LightColor");
        pCamPos_ = prog->Find(ShaderScope::View, "CameraPosition");
        pWorld_ = prog->Find(ShaderScope::Draw, "World");
        pNormal_ = prog->Find(ShaderScope::Draw, "NormalTransform");
        pbrHandles_.Find(*prog);
        charShadow_.Find(*prog);
        charFog_.Find(*prog);
        charRtao_.Find(*prog);
        charRtShadow_.Find(*prog);
        charViz_.Find(*prog);

        pbrProgram_ = std::move(prog);
        return true;
    }

    void TryInitRayTracing()
    {
        std::string error;
        auto gbufAsset = assets_->Load(RtaoPass::GBufferShaderId, error);
        auto groundGbufAsset = assets_->Load(RtaoPass::GroundGBufferShaderId, error);
        if (!gbufAsset || !groundGbufAsset)
        {
            rtaoStatusError_ = error.empty() ? "RTAO G-Buffer shaders missing." : error;
            if (GLog)
                GLog->Warning("RTAO disabled: %s", rtaoStatusError_.c_str());
            return;
        }

        auto gbufProg = std::make_unique<ShaderProgram>();
        if (!gbufProg->Create(gbufAsset, error) || !gbufProg->Prepare(model_.VertexFactory()))
        {
            rtaoStatusError_ = error.empty() ? "Failed to create rtao-gbuffer program." : error;
            if (GLog)
                GLog->Warning("RTAO disabled: %s", rtaoStatusError_.c_str());
            return;
        }
        gbufView_ = gbufProg->MakeParameters(ShaderScope::View);
        gbufMaterial_ = gbufProg->MakeParameters(ShaderScope::Material);
        gbufObject_ = gbufProg->MakeParameters(ShaderScope::Draw);
        gbufViewProj_ = gbufProg->Find(ShaderScope::View, "ViewProjection");
        gbufWorld_ = gbufProg->Find(ShaderScope::Draw, "World");
        gbufNormal_ = gbufProg->Find(ShaderScope::Draw, "NormalTransform");
        gbufHandles_.Find(*gbufProg);

        auto groundGbufProg = std::make_unique<ShaderProgram>();
        CVertexFactory groundVf;
        groundVf.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
        groundVf.mStride = sizeof(Vector3f);
        if (!groundGbufProg->Create(groundGbufAsset, error) || !groundGbufProg->Prepare(groundVf))
        {
            rtaoStatusError_ = error.empty() ? "Failed to create rtao-gbuffer-ground program." : error;
            if (GLog)
                GLog->Warning("RTAO disabled: %s", rtaoStatusError_.c_str());
            return;
        }
        groundGbufView_ = groundGbufProg->MakeParameters(ShaderScope::View);
        groundGbufMaterial_ = groundGbufProg->MakeParameters(ShaderScope::Material);
        groundGbufObject_ = groundGbufProg->MakeParameters(ShaderScope::Draw);
        groundGbufViewProj_ = groundGbufProg->Find(ShaderScope::View, "ViewProjection");
        groundGbufWorld_ = groundGbufProg->Find(ShaderScope::Draw, "World");

        RayTracingGeometryDesc charDesc{};
        charDesc.geometry = model_.GeometryBuffer();
        charDesc.vertexStride = model_.VertexFactory().GetStride();
        charDesc.positionOffset = 0;
        charDesc.vertexCount = model_.VertexCount();
        charDesc.firstIndex = 0;
        charDesc.indexCount = model_.TotalIndexCount();
        charDesc.opaque = true;
        charDesc.allowUpdate = true;
        charBlas_ = GRenderDevice->CreateRayTracingBLAS(charDesc);

        const auto* groundGeom = groundPass_.GeometryBuffer();
        RayTracingGeometryDesc groundDesc{};
        groundDesc.geometry = groundGeom;
        groundDesc.vertexStride = sizeof(Vector3f);
        groundDesc.positionOffset = 0;
        groundDesc.vertexCount = groundGeom ? groundGeom->GetVertexCount() : 0;
        groundDesc.firstIndex = 0;
        groundDesc.indexCount = static_cast<uint32>(groundPass_.IndexCount());
        groundDesc.opaque = true;
        groundDesc.allowUpdate = false;
        groundBlas_ = GRenderDevice->CreateRayTracingBLAS(groundDesc);

        sceneTlas_ = GRenderDevice->CreateRayTracingTLAS(2);
        if (!charBlas_ || !groundBlas_ || !sceneTlas_)
        {
            charBlas_.reset();
            groundBlas_.reset();
            sceneTlas_.reset();
            rtaoStatusError_ = "Failed to build Vulkan ray tracing acceleration structures.";
            if (GLog)
                GLog->Warning("RTAO disabled: %s", rtaoStatusError_.c_str());
            return;
        }

        gbufferProgram_ = std::move(gbufProg);
        groundGBufferProgram_ = std::move(groundGbufProg);
        rtaoStatusError_.clear();
    }

    bool LoadCharacterAndAnimations(const fs::path& exeDir, std::string& error)
    {
        fs::path modelFile = options_.modelPath;
        if (modelFile.empty())
        {
            modelFile = ResolveFirstExisting({
                exeDir / "assets/Xbot.glb",
                exeDir / "Xbot.glb",
                fs::current_path() / "dev/data/sample/character/Xbot.glb",
                exeDir / "../../dev/data/sample/character/Xbot.glb",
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
                exeDir / "assets/animations",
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

    void TryInitProceduralGround(const fs::path& exeDir)
    {
        const bool vk = options_.renderer == RendererType::Vulkan;
        const fs::path texPack = ResolveFirstExisting({
            exeDir / (vk ? "texturegen.vulkan.shaderpack" : "texturegen.shaderpack"),
            exeDir.parent_path() / (vk ? "texturegen.vulkan.shaderpack" : "texturegen.shaderpack"),
        });
        if (texPack.empty())
            return;

        dynamicRenderer_.SetTexturePackPath(texPack);
        try
        {
            textureGen_ = std::make_unique<TextureGenerator>(texPack);
            dynamicRenderer_.SetTextureGenerator(textureGen_.get());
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

    CharacterMoveInput HandleInteractiveInput()
    {
        const bool releaseRequested = input_.WasKeyPressed(KeyEvent::KEYCODE_ESCAPE) ||
            input_.WasKeyPressed(KeyEvent::KEYCODE_MENU);
        const bool releasedThisFrame = releaseRequested && IsRelativeMouseMode();
        if (releaseRequested)
            SetRelativeMouseMode(false);

        if (input_.WasKeyPressed(KeyEvent::KEYCODE_F1))
            showHud_ = !showHud_;
        if (input_.WasKeyPressed(KeyEvent::KEYCODE_R))
            ResetCharacterState();

        const bool imguiWantsMouse = ImGui::GetCurrentContext() &&
            (ImGui::GetIO().WantCaptureMouse || ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow));
        if (!releasedThisFrame && !IsRelativeMouseMode() && !imguiWantsMouse &&
            input_.WasMouseButtonPressed(InputState::MouseButton::Left))
        {
            SetRelativeMouseMode(true);
        }

        auto& cam = CameraComp();
        const float sens = CharComp() ? CharComp()->mouseSensitivity_ : 0.0028f;
        if (IsRelativeMouseMode())
        {
            cam.AddOrbitDelta(-input_.RawDeltaX() * sens, input_.RawDeltaY() * sens, false);
            cam.AddZoomDelta(input_.WheelDelta(), false);
        }
        else if (!imguiWantsMouse)
        {
            if (input_.IsMouseButtonDown(InputState::MouseButton::Right))
                cam.AddOrbitDelta(-input_.MoveDeltaX() * sens, input_.MoveDeltaY() * sens, false);
            cam.AddZoomDelta(input_.WheelDelta(), false);
        }

        const bool imguiWantsKeyboard = !IsRelativeMouseMode() &&
            ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard;
        CharacterMoveInput move{};
        move.cameraForwardXY = cam.GetForwardXY();
        move.cameraRightXY = cam.GetRightXY();
        if (!imguiWantsKeyboard)
        {
            if (input_.IsKeyDown(KeyEvent::KEYCODE_W) || input_.IsKeyDown(KeyEvent::KEYCODE_UP))
                move.moveForward += 1.0f;
            if (input_.IsKeyDown(KeyEvent::KEYCODE_S) || input_.IsKeyDown(KeyEvent::KEYCODE_DOWN))
                move.moveForward -= 1.0f;
            if (input_.IsKeyDown(KeyEvent::KEYCODE_D) || input_.IsKeyDown(KeyEvent::KEYCODE_RIGHT))
                move.moveRight += 1.0f;
            if (input_.IsKeyDown(KeyEvent::KEYCODE_A) || input_.IsKeyDown(KeyEvent::KEYCODE_LEFT))
                move.moveRight -= 1.0f;
            move.sprint = input_.IsKeyDown(KeyEvent::KEYCODE_SHIFT);
            move.jumpPressed = input_.WasKeyPressed(KeyEvent::KEYCODE_SPACE);
        }
        return move;
    }

    void StepCharacterAndCamera(float dt, const CharacterMoveInput& move)
    {
        GA_PROFILE_SCOPE_CAT("StepCharacterAndCamera", ProfileCategory::Update);
        // A failed deferred height source may leave the previous surface visible.
        // Do not integrate gravity or movement without its collision world.
        if (!SyncPhysicsFromScene())
            return;
        controller_.Update(move, dt);
        locomotion_.Update(controller_, dt);
        PushCharacterToScene();
        auto& cam = CameraComp();
        if (cam.rigMode_ == CameraRigMode::Follow)
        {
            const float anchor = CharComp() ? CharComp()->targetAnchorHeight_ : 1.25f;
            cam.orbitGoalTarget_ = controller_.Position() + Vector3f(0.0f, 0.0f, anchor);
            cam.StepRig(dt);
            if (physicsWorld_.IsInitialized())
                ApplyCameraCollisionToComponent(physicsWorld_, cam, dt, false);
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
        GA_PROFILE_SCOPE_CAT("CharacterSample::DrawFrame", ProfileCategory::Render);
        auto& device = *GRenderDevice;
        uint width = 0, height = 0;
        device.GetFrameBufferSize(width, height);
        if (!width || !height)
        {
            error = "Zero framebuffer size.";
            return false;
        }

        if (EnvComp().IsEnvironmentDirty())
        {
            std::string envErr;
            if (!RebuildEnvironment(envErr) && GLog)
                GLog->Warning("Environment rebuild failed: %s", envErr.c_str());
        }
        PullComponentOverrides();

        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        ScopedSceneCounters counters(agentBridge_ != nullptr);
        std::uint32_t characterDraws = 0;
        ExtractedRenderScene extracted = ExtractRenderScene(scene_, aspect);
        if (dynamicRenderer_.IsInitialized())
        {
            std::string dynErr;
            dynamicRenderer_.Prepare(extracted, dynErr);
        }
        if (terrainRenderer_.IsInitialized())
        {
            std::string terrErr;
            const bool syncTerrain = options_.Offscreen() || options_.headless;
            if (!terrainRenderer_.Prepare(extracted, syncTerrain, terrErr) && GLog)
                GLog->Warning("CharacterSample TerrainRenderer prepare failed: %s", terrErr.c_str());
            if (!extracted.terrains.empty())
                SyncPhysicsFromScene();
        }

        auto& pp = PostProcessComp();
        const RenderVisualizationMode cvarViz = GetRenderVisualizationCVar();
        const RenderVisualizationMode vizMode =
            (pp.visualizationMode_ != RenderVisualizationMode::Lit) ? pp.visualizationMode_ : cvarViz;
        const AnalyticLight sun = extracted.hasPrimaryLight ? extracted.primaryLight : SunComp().ToAnalyticLight();
        const FogSettings fog = extracted.environment ? extracted.environment->fog_ : FogSettings{};
        const InfiniteGroundSettings groundSettings = extracted.environment ? extracted.environment->ground_ : InfiniteGroundSettings{};

        if (!model_.UpdateSkinning(skinningPass_, skinningShader_, locomotion_.JointMatrices(), error))
            return false;

        const Matrix4f charWorld = CharacterWorldMatrix();
        const Matrix4f& viewProj = extracted.camera.viewProj;
        Matrix4f invViewProj;
        MatrixInverse(invViewProj, viewProj);
        const Matrix4f& clipToSky = extracted.camera.clipToSky;
        const Vector3f& eye = extracted.camera.eye;

        RtaoFrame rtaoFrame{};
        RtShadowFrame rtShadowFrame{};
        rtaoActiveLastFrame_ = false;
        rtShadowActiveLastFrame_ = false;
        const bool rtReady = device.SupportsRayTracing() &&
            charBlas_ && groundBlas_ && sceneTlas_ && gbufferProgram_ && groundGBufferProgram_;
        // Flat groundBlas_ cannot represent sculpted heightfields; use DirectionalShadowPass when terrains are active.
        const bool allowGroundRt = rtReady && extracted.terrains.empty();
        const bool wantRtao = allowGroundRt && pp.rtao_.enabled;
        const bool wantRtShadow = allowGroundRt && pp.shadowMode_ == SceneShadowMode::RayTraced;
        if (wantRtao || wantRtShadow)
        {
            std::string rtErr;
            RayTracingGeometryDesc charRefit{};
            charRefit.geometry = model_.GeometryBuffer();
            charRefit.vertexStride = model_.VertexFactory().GetStride();
            charRefit.positionOffset = 0;
            charRefit.vertexCount = model_.VertexCount();
            charRefit.firstIndex = 0;
            charRefit.indexCount = model_.TotalIndexCount();
            charRefit.opaque = true;
            charRefit.allowUpdate = true;

            const Matrix4f groundWorld = InfiniteGroundPass::ComputeWorldMatrix(eye);
            const std::array<RayTracingInstanceDesc, 2> instances{{
                {charBlas_.get(), charWorld, 0u, 0xFFu, true},
                {groundBlas_.get(), groundWorld, 1u, 0xFFu, true},
            }};

            if (device.UpdateRayTracingBLAS(*charBlas_, charRefit, true) &&
                device.UpdateRayTracingTLAS(*sceneTlas_, instances.data(),
                    static_cast<uint32>(instances.size()), true) &&
                rtaoPass_.BeginGBufferPass(width, height, rtErr))
            {
                device.SetRasterizerState(RasterizerDesc{true, CullMode::Back, FillMode::Solid});
                const bool gbufGroundOk = extracted.terrains.empty()
                    ? groundPass_.DrawGBuffer(*groundGBufferProgram_,
                        groundGbufView_, groundGbufMaterial_, groundGbufObject_,
                        groundGbufViewProj_, groundGbufWorld_, viewProj, eye)
                    : (!terrainRenderer_.IsInitialized() || terrainRenderer_.DrawGBuffer(extracted, rtErr));
                if (gbufViewProj_)
                    gbufView_.Set(gbufViewProj_, viewProj);
                const bool gbufCharOk = model_.DrawGBuffer(*gbufferProgram_,
                    gbufView_, gbufMaterial_, gbufObject_,
                    gbufHandles_, gbufWorld_, gbufNormal_, charWorld);
                rtaoPass_.EndGBufferPass();

                if (gbufGroundOk && gbufCharOk)
                {
                    if (wantRtao)
                    {
                        std::string rtaoErr;
                        rtaoFrame = rtaoPass_.Execute(*assets_, *sceneTlas_, invViewProj,
                            width, height, pp.rtao_, rtaoErr);
                        rtaoActiveLastFrame_ = static_cast<bool>(rtaoFrame);
                        if (!rtaoErr.empty())
                            rtaoStatusError_ = rtaoErr;
                        else if (rtaoActiveLastFrame_)
                            rtaoStatusError_.clear();
                    }

                    if (wantRtShadow && rtaoPass_.DepthTarget() && rtaoPass_.NormalTarget())
                    {
                        std::string rtShadowErr;
                        rtShadowFrame = rtShadowPass_.Execute(*assets_, *sceneTlas_,
                            *rtaoPass_.DepthTarget(), *rtaoPass_.NormalTarget(),
                            invViewProj, sun.directionToLight, width, height, pp.rtShadow_, rtShadowErr);
                        rtShadowActiveLastFrame_ = static_cast<bool>(rtShadowFrame);
                        if (!rtShadowErr.empty())
                            rtShadowStatusError_ = rtShadowErr;
                        else if (rtShadowActiveLastFrame_)
                            rtShadowStatusError_.clear();
                    }
                }
            }
        }

        // Stage 1 & 2: Same-frame Occluder Depth Pre-pass + Conservative Hi-Z Pyramid (top-level, outside any RenderPass)
        bool depthPrepassActive = false;
        const bool hasGpuDriven = dynamicRenderer_.IsInitialized() && dynamicRenderer_.HasGpuDrivenBatches();
        const bool gpuFrozen = hasGpuDriven && dynamicRenderer_.GpuDriven().IsFrozenMainActive();
        const bool wantDepthPrepass = hiZPass_.IsInitialized() && !gpuFrozen &&
            (!extracted.terrains.empty() || hasGpuDriven);
        if (wantDepthPrepass)
        {
            if (hasGpuDriven && dynamicRenderer_.GpuDriven().HasOccluderBatches())
            {
                std::string occCullErr;
                dynamicRenderer_.ExecuteGpuCulling(GpuDrivenScene::CullPassKind::OccluderPrepass,
                    viewProj, eye, extracted.camera.fovRadians, extracted.camera.nearPlane,
                    nullptr, 0u, 0u, 0u, false, occCullErr);
            }
            std::string hizErr;
            if (hiZPass_.BeginDepthPrepass(width, height, hizErr))
            {
                if (terrainRenderer_.IsInitialized() && !extracted.terrains.empty())
                {
                    std::string terrDepthErr;
                    terrainRenderer_.DrawDepth(extracted, terrDepthErr);
                }
                if (dynamicRenderer_.IsInitialized())
                {
                    std::string occErr;
                    dynamicRenderer_.DrawDepthOccluders(extracted, occErr);
                }
                hiZPass_.EndDepthPrepass();
                if (hiZPass_.BuildPyramid(hizErr))
                    depthPrepassActive = true;
                else if (GLog)
                    GLog->Warning("CharacterSample HiZPass::BuildPyramid failed: %s", hizErr.c_str());
            }
            else if (GLog)
            {
                GLog->Warning("CharacterSample HiZPass::BeginDepthPrepass failed: %s", hizErr.c_str());
            }
        }

        // Stage 3: Directional Shadow Pass (spatial off-frustum static casters + pre-render GPU shadow culling)
        DirectionalShadowFrame shadowFrame;
        const bool useShadowMap = (pp.shadowMode_ == SceneShadowMode::ShadowMap) ||
            (pp.shadowMode_ == SceneShadowMode::RayTraced && !rtShadowActiveLastFrame_);
        if (useShadowMap)
        {
            const Vector3f p = controller_.Position();
            const bool hasTerrains = !extracted.terrains.empty();
            const Vector3f shadowCenter(p.x, p.y, hasTerrains ? p.z : 0.0f);
            const float zBelow = hasTerrains ? (std::max)(8.0f, extracted.shadowBoundsRadius) : 0.5f;
            const float zAbove = hasTerrains ? (std::max)(12.0f, extracted.shadowBoundsRadius) : 4.5f;
            const AABB characterBounds(
                shadowCenter + Vector3f(-extracted.shadowBoundsRadius, -extracted.shadowBoundsRadius, -zBelow),
                shadowCenter + Vector3f(extracted.shadowBoundsRadius, extracted.shadowBoundsRadius, zAbove));
            const AABB shadowBounds = extracted.DirectionalShadowBounds(characterBounds);

            std::vector<ShadowCasterDraw> casters = model_.BuildShadowCasters(charWorld);
            if (dynamicRenderer_.IsInitialized())
            {
                const auto shadowOnlyModels = ExtractShadowOnlyModels(scene_, shadowBounds, extracted);
                const auto dynCasters = dynamicRenderer_.CollectShadowCasters(extracted, &shadowOnlyModels);
                casters.insert(casters.end(), dynCasters.begin(), dynCasters.end());
            }
            const bool hasTerrainShadow = terrainRenderer_.IsInitialized() && hasTerrains;
            const bool hasGpuShadow = hasGpuDriven && dynamicRenderer_.GpuDriven().HasShadowBatches();
            std::function<bool(const Matrix4f&)> preShadowCompute;
            if (hasGpuShadow)
            {
                preShadowCompute = [&](const Matrix4f& lightWorldToClip) {
                    std::string shadowCullErr;
                    return dynamicRenderer_.ExecuteGpuCulling(GpuDrivenScene::CullPassKind::ShadowPass,
                        lightWorldToClip, eye, extracted.camera.fovRadians, extracted.camera.nearPlane,
                        nullptr, 0u, 0u, 0u, false, shadowCullErr);
                };
            }
            std::function<bool(const Matrix4f&)> extraShadowCasters;
            if (hasTerrainShadow || hasGpuShadow)
            {
                extraShadowCasters = [&](const Matrix4f& lightWorldToClip) {
                    bool ok = true;
                    if (hasTerrainShadow)
                    {
                        std::string terrShadowErr;
                        ok &= terrainRenderer_.DrawShadow(extracted, lightWorldToClip, terrShadowErr);
                    }
                    if (hasGpuShadow)
                    {
                        std::string gpuShadowErr;
                        ok &= dynamicRenderer_.DrawGpuShadowCasters(lightWorldToClip, gpuShadowErr);
                    }
                    return ok;
                };
            }
            if (!casters.empty() || hasTerrainShadow || hasGpuShadow)
            {
                std::string shadowErr;
                shadowFrame = shadowPass_.Render(shadowCasterShader_, shadowBounds, sun.directionToLight,
                    casters.data(), casters.size(), shadowErr, extracted.shadowTexelSnapping,
                    instancedShadowCasterShader_, extraShadowCasters, preShadowCompute);
                if (shadowFrame)
                {
                    shadowFrame.normalBias = extracted.shadowNormalBias;
                    shadowFrame.depthBias = extracted.shadowDepthBias;
                }
            }
        }

        // Stage 4: Main View GPU Driven Frustum + Distance + LOD + Conservative Hi-Z Culling (top-level)
        if (hasGpuDriven)
        {
            std::string mainCullErr;
            if (!dynamicRenderer_.ExecuteGpuCulling(GpuDrivenScene::CullPassKind::MainView,
                    viewProj, eye, extracted.camera.fovRadians, extracted.camera.nearPlane,
                    depthPrepassActive ? hiZPass_.PyramidTexture() : nullptr,
                    depthPrepassActive ? hiZPass_.HiZWidth() : 0u,
                    depthPrepassActive ? hiZPass_.HiZHeight() : 0u,
                    depthPrepassActive ? hiZPass_.MipCount() : 0u,
                    depthPrepassActive, mainCullErr,
                    depthPrepassActive ? hiZPass_.DepthWidth() : 0u,
                    depthPrepassActive ? hiZPass_.DepthHeight() : 0u) && GLog)
            {
                GLog->Warning("CharacterSample main GPU culling failed: %s", mainCullErr.c_str());
            }
        }

        device.SetViewport(0, 0, width, height);
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
            Color(0.0f, 0.0f, 0.0f, 1.0f));

        const bool showSky = !extracted.environment || extracted.environment->showSky_;
        const bool showGround = extracted.terrains.empty() &&
            (!extracted.environment || extracted.environment->infiniteGroundEnabled_);
        bool drawOk = true;
        auto drawScene = [&]
        {
            std::string sceneErr;
            const bool hdrOk = hdrScene_.Draw(width, height, showSky ? &clipToSky : nullptr,
                pp.exposureEv_, pp.bloom_, vizMode, [&]
            {
                device.SetRasterizerState(RasterizerDesc{true, CullMode::Back, FillMode::Solid});
                if (showGround)
                {
                    if (!groundPass_.Draw(groundSettings, viewProj, eye, sun.directionToLight, sun.color,
                            sun.intensity, shadowFrame, fog, rtaoFrame, rtShadowFrame, vizMode, sceneErr))
                    {
                        drawOk = false;
                        error = sceneErr;
                        return;
                    }
                }
                if (terrainRenderer_.IsInitialized() && !extracted.terrains.empty())
                {
                    std::string terrErr;
                    if (!terrainRenderer_.DrawOpaque(extracted, environment_, &shadowFrame, &fog,
                            &rtaoFrame, &rtShadowFrame, vizMode, terrErr, depthPrepassActive))
                    {
                        drawOk = false;
                        error = terrErr;
                        return;
                    }
                }

                if (depthPrepassActive)
                    device.SetDepthStencilState(DepthStencilDesc{true, true, CompareFunc::LessEqual});

                if (pViewProj_) charView_.Set(pViewProj_, viewProj);
                if (pLightDir_) charView_.Set(pLightDir_, sun.directionToLight);
                if (pLightInt_) charView_.Set(pLightInt_, sun.intensity);
                if (pLightCol_) charView_.Set(pLightCol_, sun.color);
                if (pCamPos_) charView_.Set(pCamPos_, eye);
                extracted.lightRig.Bind(*pbrProgram_, charView_);
                charShadow_.Apply(charView_, charMaterial_, shadowFrame);
                charFog_.Apply(charView_, fog);
                charRtao_.Apply(charView_, charMaterial_, rtaoFrame);
                charRtShadow_.Apply(charView_, charMaterial_, rtShadowFrame);
                charViz_.Apply(charView_, vizMode);

                const auto beforeCharacter = counters.draws;
                if (!model_.Draw(*pbrProgram_, charView_, charMaterial_, charObject_, pbrHandles_,
                        pWorld_, pNormal_, charWorld))
                {
                    if (depthPrepassActive)
                        device.SetDepthStencilState(DepthStencilDesc{true, true, CompareFunc::Less});
                    drawOk = false;
                    error = "Character PBR draw failed.";
                    return;
                }
                characterDraws += counters.draws - beforeCharacter;

                if (dynamicRenderer_.IsInitialized() && (!extracted.dynamicModels.empty() || hasGpuDriven))
                {
                    std::string dynErr;
                    dynamicRenderer_.DrawOpaque(extracted, environment_, &shadowFrame, &fog, vizMode, dynErr);
                }

                if (depthPrepassActive)
                    device.SetDepthStencilState(DepthStencilDesc{true, true, CompareFunc::Less});
            }, sceneErr, depthPrepassActive ? hiZPass_.DepthTarget() : nullptr);
            if (!hdrOk)
            {
                drawOk = false;
                error = sceneErr;
            }
        };

        std::string fxaaErr;
        const bool useFxaa = pp.fxaaEnabled_ && vizMode == RenderVisualizationMode::Lit;
        if (!(useFxaa && postProcess_ &&
            postProcess_.TryDrawFxaa(width, height, {0, 0, width, height}, Color::BLACK, drawScene, fxaaErr)))
        {
            drawScene();
        }
        if (hasGpuDriven && drawOk)
        {
            const bool exactReadback = options_.Offscreen() || options_.headless;
            dynamicRenderer_.UpdateGpuStatsReadback(exactReadback);
        }
        if (agentBridge_ && drawOk)
        {
            SceneFrameInfo info;
            info.surfaceStats = dynamicRenderer_.SurfaceStats();
            info.width = static_cast<int>(width);
            info.height = static_cast<int>(height);
            info.hdr = true;
            info.hdrAvailable = static_cast<bool>(hdrScene_);
            info.shadowMap = static_cast<bool>(shadowFrame);
            info.rtShadow = rtShadowActiveLastFrame_;
            info.rtao = rtaoActiveLastFrame_;
            info.dynamicReceivesShadow = true;
            info.infiniteGroundLightSlots = 1;
            info.gpuDriven = dynamicRenderer_.GpuDriven().GetLastFrameStats();
            info.spatialIndex = extracted.spatialStats;
            if (hiZPass_.IsReady())
            {
                info.exportHiZ = [this](int mipLevel, std::vector<std::uint8_t>& outRgba, uint32& outW, uint32& outH,
                    float& outMinD, float& outMaxD, std::string& outErr) {
                    return hiZPass_.ExportDepthOrMipRgba8(mipLevel, outRgba, outW, outH, outMinD, outMaxD, outErr);
                };
            }
            {
                const auto texStats = dynamicRenderer_.GetTextureMemoryStats();
                info.textureCount = texStats.cachedTextures + texStats.trackedExternalTextures;
                info.compressedTextureCount = texStats.compressedTextures;
                info.textureVramBytes = texStats.totalVramBytes;
                model_.AccumulateTextureStats(info.textureCount, info.compressedTextureCount, info.textureVramBytes);
                if (terrainRenderer_.IsInitialized())
                {
                    const auto terrStats = terrainRenderer_.GetLastFrameStats();
                    info.terrainCount = terrStats.terrainCount;
                    info.terrainVisiblePatches = terrStats.visiblePatches;
                    info.terrainTriangles = terrStats.renderedTriangles;
                    info.terrainVramBytes = terrStats.vramBytes;
                    info.terrainUncompressedEquivalentBytes = terrStats.uncompressedEquivalentBytes;
                    info.terrainBuildState = terrStats.buildState;
                    info.terrainBuildProgress = terrStats.buildProgress;
                    info.textureVramBytes += terrStats.vramBytes;
                }
            }
            if (const SceneNode* charNode = scene_.FindByPath("/Character"))
            {
                ExternalNodeRenderState charState;
                charState.nodeId = charNode->Id();
                charState.pathType = "character_skinned";
                charState.ready = model_.GeometryBuffer() != nullptr;
                charState.draws = characterDraws;
                charState.castsShadow = charState.ready && (info.shadowMap || info.rtShadow);
                charState.receivesShadow = charState.castsShadow;
                std::vector<Vector3f> corners;
                model_.RestBounds().GetVertexPos(corners);
                for (const auto& p : corners)
                    charState.worldBounds.Merge(p * charWorld);
                info.externalNodes.push_back(charState);
            }
            agentBridge_->Diagnostics().Publish(extracted, info, counters);
        }
        return drawOk;
    }

    void DrawHud()
    {
        GA_PROFILE_SCOPE_CAT("CharacterSample::DrawHud", ProfileCategory::UI);
        ImGui::SetNextWindowPos(ImVec2(14.0f, 14.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowBgAlpha(0.74f);
        ImGui::Begin("CharacterSample (F1)", nullptr, ImGuiWindowFlags_AlwaysAutoResize);

        const float fps = smoothedMs_ > 0.01f ? 1000.0f / smoothedMs_ : 0.0f;
        ImGui::Text("Backend: %s  |  %.1f FPS (%.2f ms)", options_.BackendName(), fps, smoothedMs_);
        ImGui::Text("Mouse: %s", IsRelativeMouseMode()
            ? "LOCKED (Esc / Alt to release)"
            : "FREE (Click viewport to lock, or hold RMB)");
        const auto& pos = controller_.Position();
        ImGui::Text("State: %s | Grounded: %s | Speed: %.2f m/s | Pos: (%.2f, %.2f, %.2f)",
            LocomotionStateName(locomotion_.State()), controller_.IsGrounded() ? "Yes" : "No",
            controller_.HorizontalSpeed(), pos.x, pos.y, pos.z);
        ImGui::Text("Slope: %.1f deg | Sliding: %s | CamDist: %.2f m",
            controller_.SlopeAngleDeg(), controller_.IsSliding() ? "Yes" : "No",
            CameraComp().resolvedOrbitDistance_);
        ImGui::Text("WASD Move | Shift Run | Space Jump | Wheel Zoom | R Reset");
        ImGui::Checkbox("Scene Inspector", &showInspector_);
        if (proceduralGroundTex_)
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

        for (const auto& mat : locomotion_.JointMatrices())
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

        std::cout << options_.BackendName() << " CharacterSample smoke passed: walkDist="
                  << walkDist << "m, runDist=" << runDist << "m, maxJumpZ=" << maxZ
                  << "m, clips=" << allClips_.size() << '\n';
        return true;
    }

    Options options_;
    Scene scene_;
    std::unique_ptr<SceneAgentBridge> agentBridge_;
    ScopedCheckpointProvider characterCheckpoint_;
    SceneInspectorUi inspector_;

    InputState input_;
    PhysicsWorld physicsWorld_;
    CharacterController controller_;
    CharacterLocomotion locomotion_;

    std::unique_ptr<IShaderAssetLibrary> assets_;
    std::shared_ptr<const ShaderAsset> skinningShader_;
    std::shared_ptr<const ShaderAsset> shadowCasterShader_;
    std::shared_ptr<const ShaderAsset> instancedShadowCasterShader_;
    std::shared_ptr<const ShaderAsset> pbrShader_;
    std::unique_ptr<ShaderProgram> pbrProgram_;
    ShaderProgram::Parameters charView_, charMaterial_, charObject_;
    ShaderProgram::Parameter pViewProj_, pLightDir_, pLightInt_, pLightCol_, pCamPos_, pWorld_, pNormal_;
    PbrMaterialBindingHandles pbrHandles_;
    DirectionalShadowReceiver charShadow_;
    AtmosphereFogReceiver charFog_;
    RtaoReceiver charRtao_;
    RtShadowReceiver charRtShadow_;
    RenderVisualizationReceiver charViz_;
    SceneDynamicRenderer dynamicRenderer_;
    TerrainRenderer terrainRenderer_;
    HiZPass hiZPass_;

    RtaoPass rtaoPass_;
    RtShadowPass rtShadowPass_;
    std::unique_ptr<RayTracingBLAS> charBlas_;
    std::unique_ptr<RayTracingBLAS> groundBlas_;
    std::unique_ptr<RayTracingTLAS> sceneTlas_;
    std::unique_ptr<ShaderProgram> gbufferProgram_;
    ShaderProgram::Parameters gbufView_, gbufMaterial_, gbufObject_;
    ShaderProgram::Parameter gbufViewProj_, gbufWorld_, gbufNormal_;
    PbrMaterialBindingHandles gbufHandles_;
    std::unique_ptr<ShaderProgram> groundGBufferProgram_;
    ShaderProgram::Parameters groundGbufView_, groundGbufMaterial_, groundGbufObject_;
    ShaderProgram::Parameter groundGbufViewProj_, groundGbufWorld_;
    bool rtaoActiveLastFrame_ = false;
    bool rtShadowActiveLastFrame_ = false;
    std::string rtaoStatusError_;
    std::string rtShadowStatusError_;

    StudioEnvironment environment_;
    HdrScene hdrScene_;
    PostProcess postProcess_;
    DirectionalShadowPass shadowPass_;
    SkinningPass skinningPass_;
    ProfilerOverlay profilerOverlay_;
    InfiniteGroundPass groundPass_;
    SkinnedModel model_;
    std::vector<Animation::NamedAnimationClip> allClips_;

    std::unique_ptr<TextureGenerator> textureGen_;
    std::shared_ptr<Texture> proceduralGroundTex_;
    float smoothedMs_ = 16.67f;
    bool showHud_ = true;
    bool showInspector_ = false;
    fs::path loadedModelPath_;
    std::string lastError_;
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
            else if (arg == L"--model")
                options.modelPath = fs::absolute(nextValue());
            else if (arg == L"--anim-dir")
                options.animDir = fs::absolute(nextValue());
            else if (arg == L"--width")
                options.width = ParseUnsigned(nextValue(), 64, 4096);
            else if (arg == L"--height")
                options.height = ParseUnsigned(nextValue(), 64, 4096);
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
            else if (arg == L"--headless")
                options.headless = true;
            else if (arg == L"--help")
            {
                std::cout << "CharacterSample --renderer dx11|vulkan [--model FILE.glb] [--anim-dir DIR]\n"
                             "  [--width W --height H] [--smoke] [--pose idle|walk|run|jump] [--png FILE]\n"
                             "  [--terrain-preset flat|nordic_hills|alpine_ridge|canyon|plateau]\n"
                             "  [--viz MODE] [--rtao on|off] [--shadow off|shadowmap|rt]\n"
                             "  [--asset-library DIR] (repeatable)\n"
                             "  [--agent-pipe NAME] [--agent-mode readonly|dev] [--headless]\n";
                return EXIT_SUCCESS;
            }
            else
            {
                throw std::runtime_error("Unknown command line argument. Use --help.");
            }
        }

        AssetCatalog::Global().MountFromEnvironment();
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
        window.title = L"AuroraEngine CharacterSample";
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
