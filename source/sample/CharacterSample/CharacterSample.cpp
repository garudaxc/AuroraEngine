#include "CharacterController.h"
#include "CharacterLocomotion.h"

#include "Core/AgentServer.h"
#include "Core/Application.h"
#include "Core/CheckpointRegistry.h"
#include "Core/CmdSystem.h"
#include "Core/EngineCVars.h"
#include "Core/InspectHub.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "PlatformWin.h"
#include "Render/AtmosphereFog.h"
#include "Render/DirectionalShadow.h"
#include "Render/FrameReadback.h"
#include "Render/Gui.h"
#include "Render/HdrScene.h"
#include "Render/InfiniteGround.h"
#include "Render/PostProcess.h"
#include "Render/ProfilerOverlay.h"
#include "Render/RayTracing.h"
#include "Render/RenderVisualization.h"
#include "Render/RtaoPass.h"
#include "Render/RtShadowPass.h"
#include "Render/SkinnedModel.h"
#include "Render/SkinningPass.h"
#include "Render/StudioEnvironment.h"
#include "Render/TextureGen/TextureGraph.h"
#include "Resource/FbxAnimationLoader.h"
#include "Resource/GltfSceneLoader.h"
#include "Scene/InputState.h"
#include "Scene/ThirdPersonCamera.h"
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

enum class ShadowMode
{
    Off = 0,
    ShadowMap = 1,
    RayTraced = 2,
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
    std::optional<RenderVisualizationMode> vizOverride;
    std::optional<bool> rtaoOverride;
    std::optional<ShadowMode> shadowOverride;
    std::wstring agentPipe;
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
            pbrShader_ = assets_->Load("forward-pbr", error);
            if (!skinningShader_ || !shadowCasterShader_ || !pbrShader_)
                return Fail(error.empty() ? "Required character shaders are missing." : error);

            if (!groundPass_.Create(*assets_, environment_, error))
                return Fail(error);

            if (!CreateCharacterProgram(error))
                return Fail(error);

            postProcess_.Create(*assets_, error);

            if (!LoadCharacterAndAnimations(exeDir, error))
                return Fail(error);

            if (options_.vizOverride)
            {
                vizMode_ = *options_.vizOverride;
                SetRenderVisualizationCVar(vizMode_);
            }
            if (options_.rtaoOverride)
                rtaoSettings_.enabled = *options_.rtaoOverride;

            if (GRenderDevice && GRenderDevice->SupportsRayTracing())
                TryInitRayTracing();

            const bool rtAvailable = GRenderDevice && GRenderDevice->SupportsRayTracing() && sceneTlas_ != nullptr;
            if (options_.shadowOverride)
                shadowMode_ = *options_.shadowOverride;
            else
                shadowMode_ = rtAvailable ? ShadowMode::RayTraced : ShadowMode::ShadowMap;

            TryInitProceduralGround(exeDir);

            controller_.Reset(Vector3f::ZERO, -Mathf::HALF_PI);
            camera_.Reset(controller_.Position() + Vector3f(0.0f, 0.0f, targetAnchorHeight_));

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
        SetRelativeMouseMode(false);
        input_.Detach();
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

        const CharacterMoveInput move = HandleInteractiveInput();
        const float targetFov = Mathf::PI / 3.0f + (controller_.HorizontalSpeed() > 3.5f ? 0.08f : 0.0f);
        camera_.fovRadians += (targetFov - camera_.fovRadians) * (1.0f - std::exp(-8.0f * clampedDt));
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

    struct AgentBindingGuard
    {
        ScopedInspectNode inspect;
        ScopedCheckpointProvider checkpoint;
    };

    AgentBindingGuard RegisterAgentSupport(AgentServer& server)
    {
        using nlohmann::json;
        auto shadowModeName = [](ShadowMode mode) -> const char* {
            switch (mode)
            {
            case ShadowMode::Off: return "off";
            case ShadowMode::RayTraced: return "rt";
            default: return "shadowmap";
            }
        };
        auto buildStateJson = [this, shadowModeName]() -> json {
            const Vector3f pos = controller_.Position();
            const Vector3f vel = controller_.Velocity();
            const Vector3f eye = camera_.GetEye();
            const Vector3f target = camera_.GetTarget();
            return json{
                {"position", json::array({pos.x, pos.y, pos.z})},
                {"velocity", json::array({vel.x, vel.y, vel.z})},
                {"horizontal_speed", controller_.HorizontalSpeed()},
                {"facing_yaw", controller_.FacingYaw()},
                {"grounded", controller_.IsGrounded()},
                {"locomotion_state", LocomotionStateName(locomotion_.State())},
                {"camera", json{
                    {"yaw", camera_.yaw},
                    {"pitch", camera_.pitch},
                    {"distance", camera_.distance},
                    {"target_distance", camera_.targetDistance},
                    {"eye", json::array({eye.x, eye.y, eye.z})},
                    {"target", json::array({target.x, target.y, target.z})},
                }},
                {"shadow_mode", shadowModeName(shadowMode_)},
                {"viz_mode", RenderVisualizationModeName(vizMode_)},
                {"rtao_enabled", rtaoSettings_.enabled},
                {"model_path", loadedModelPath_.empty() ? json(nullptr) : json(loadedModelPath_.u8string())},
                {"clip_count", allClips_.size()},
            };
        };

        server.RegisterCommand(
            AgentCommandSpec{
                "character.reset",
                "app",
                "Reset character controller, camera, and input state to origin.",
                json{{"type", "object"}, {"properties", json::object()}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json&, const AgentRequestContext&) -> AgentResponse {
                controller_.Reset(Vector3f::ZERO, -Mathf::HALF_PI);
                locomotion_.Reset();
                camera_.Reset(controller_.Position() + Vector3f(0.0f, 0.0f, targetAnchorHeight_));
                input_.ClearAll();
                server.BumpRevision("character.reset");
                return AgentResponse::Ok(buildStateJson());
            });

        server.RegisterCommand(
            AgentCommandSpec{
                "character.set_viz",
                "app",
                "Switch render visualization mode (lit, base-color, world-normal, etc.).",
                json{{"type", "object"}, {"required", json::array({"mode"})}, {"properties", json{
                    {"mode", json{{"type", "string"}}},
                }}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                const auto it = params.find("mode");
                if (it == params.end() || !it->is_string())
                    return AgentResponse::Fail("invalid_params", "Expected a visualization mode string.");
                RenderVisualizationMode mode{};
                if (!ParseRenderVisualizationMode(it->get_ref<const std::string&>(), mode))
                    return AgentResponse::Fail("invalid_mode", "Unknown visualization mode: " + it->get_ref<const std::string&>());
                vizMode_ = mode;
                SetRenderVisualizationCVar(mode);
                server.BumpRevision("character.set_viz");
                return AgentResponse::Ok(buildStateJson());
            });

        server.RegisterCommand(
            AgentCommandSpec{
                "character.set_shadow",
                "app",
                "Switch shadow mode (off, shadowmap, rt).",
                json{{"type", "object"}, {"required", json::array({"mode"})}, {"properties", json{
                    {"mode", json{{"type", "string"}, {"enum", json::array({"off", "shadowmap", "rt"})}}},
                }}},
                AgentPermission::RuntimeMutate,
                false,
            },
            [this, &server, buildStateJson](const json& params, const AgentRequestContext&) -> AgentResponse {
                const auto it = params.find("mode");
                if (it == params.end() || !it->is_string())
                    return AgentResponse::Fail("invalid_params", "Expected mode off, shadowmap, or rt.");
                const auto& mode = it->get_ref<const std::string&>();
                if (mode == "off") shadowMode_ = ShadowMode::Off;
                else if (mode == "shadowmap") shadowMode_ = ShadowMode::ShadowMap;
                else if (mode == "rt") shadowMode_ = ShadowMode::RayTraced;
                else return AgentResponse::Fail("invalid_mode", "Expected off, shadowmap, or rt.");
                server.BumpRevision("character.set_shadow");
                return AgentResponse::Ok(buildStateJson());
            });

        AgentBindingGuard guard;
        guard.inspect = ScopedInspectNode(InspectHub::Get(), "character",
            "Character controller, locomotion, camera, and render state.",
            [buildStateJson](AgentDetailLevel) -> json { return buildStateJson(); });
        guard.checkpoint = ScopedCheckpointProvider(CheckpointRegistry::Get(), "character",
            CheckpointProvider{
                [this]() -> json {
                    const CharacterControllerState cs = controller_.CaptureState();
                    return json{
                        {"position", json::array({cs.position.x, cs.position.y, cs.position.z})},
                        {"velocity", json::array({cs.velocity.x, cs.velocity.y, cs.velocity.z})},
                        {"facing_yaw", cs.facingYaw},
                        {"grounded", cs.grounded},
                        {"just_jumped", cs.justJumped},
                        {"just_landed", cs.justLanded},
                        {"wants_sprint", cs.wantsSprint},
                        {"coyote_timer", cs.coyoteTimer},
                        {"jump_buffer_timer", cs.jumpBufferTimer},
                        {"landing_timer", cs.landingTimer},
                        {"camera_yaw", camera_.yaw},
                        {"camera_pitch", camera_.pitch},
                        {"camera_distance", camera_.distance},
                        {"camera_target_distance", camera_.targetDistance},
                        {"shadow_mode", static_cast<int>(shadowMode_)},
                        {"viz_mode", static_cast<int>(vizMode_)},
                        {"rtao_enabled", rtaoSettings_.enabled},
                    };
                },
                [this](const json& data, std::string& error) -> bool {
                    if (!data.is_object())
                    {
                        error = "Expected object for character checkpoint.";
                        return false;
                    }
                    CharacterControllerState cs = controller_.CaptureState();
                    if (const auto it = data.find("position"); it != data.end() && it->is_array() && it->size() == 3)
                        cs.position = Vector3f((*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>());
                    if (const auto it = data.find("velocity"); it != data.end() && it->is_array() && it->size() == 3)
                        cs.velocity = Vector3f((*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>());
                    cs.facingYaw = data.value("facing_yaw", cs.facingYaw);
                    cs.grounded = data.value("grounded", cs.grounded);
                    cs.justJumped = data.value("just_jumped", cs.justJumped);
                    cs.justLanded = data.value("just_landed", cs.justLanded);
                    cs.wantsSprint = data.value("wants_sprint", cs.wantsSprint);
                    cs.coyoteTimer = data.value("coyote_timer", cs.coyoteTimer);
                    cs.jumpBufferTimer = data.value("jump_buffer_timer", cs.jumpBufferTimer);
                    cs.landingTimer = data.value("landing_timer", cs.landingTimer);
                    controller_.RestoreState(cs);
                    locomotion_.Reset();
                    locomotion_.Update(controller_, 0.0f);
                    camera_.Reset(cs.position + Vector3f(0.0f, 0.0f, targetAnchorHeight_));
                    camera_.yaw = data.value("camera_yaw", camera_.yaw);
                    camera_.pitch = data.value("camera_pitch", camera_.pitch);
                    camera_.distance = data.value("camera_distance", camera_.distance);
                    camera_.targetDistance = data.value("camera_target_distance", camera_.targetDistance);
                    camera_.Update(cs.position + Vector3f(0.0f, 0.0f, targetAnchorHeight_), 0.0f);
                    input_.ClearAll();
                    shadowMode_ = static_cast<ShadowMode>(data.value("shadow_mode", static_cast<int>(shadowMode_)));
                    vizMode_ = static_cast<RenderVisualizationMode>(data.value("viz_mode", static_cast<int>(vizMode_)));
                    SetRenderVisualizationCVar(vizMode_);
                    rtaoSettings_.enabled = data.value("rtao_enabled", rtaoSettings_.enabled);
                    return true;
                },
            });
        return guard;
    }

private:
    static bool Fail(const std::string& message)
    {
        std::cerr << message << '\n';
        if (GLog)
            GLog->Error("%s", message.c_str());
        return false;
    }

    bool RebuildEnvironment(std::string& error)
    {
        envSettings_ = MakeEnvironmentPreset(EnvironmentPreset::OutdoorDay);
        envSettings_.sunDirection = sunDirection_;
        envSettings_.sunDirection.Normalize();
        if (!environment_.Create(envSettings_, error))
            return false;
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

        targetAnchorHeight_ = std::clamp(model_.CharacterHeight() * 0.72f, 0.8f, 1.8f);
        allClips_ = std::move(scene.animations);

        // Scan external animations directory for Mixamo-compatible FBX / GLB clips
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

        try
        {
            textureGen_ = std::make_unique<TextureGenerator>(texPack);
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
        // Escape / Alt releases locked mouse cursor
        const bool releaseRequested = input_.WasKeyPressed(KeyEvent::KEYCODE_ESCAPE) ||
            input_.WasKeyPressed(KeyEvent::KEYCODE_MENU);
        const bool releasedThisFrame = releaseRequested && IsRelativeMouseMode();
        if (releaseRequested)
            SetRelativeMouseMode(false);

        if (input_.WasKeyPressed(KeyEvent::KEYCODE_F1))
            showHud_ = !showHud_;

        if (input_.WasKeyPressed(KeyEvent::KEYCODE_R))
        {
            controller_.Reset(Vector3f::ZERO, -Mathf::HALF_PI);
            locomotion_.Reset();
            camera_.yaw = -Mathf::HALF_PI;
            camera_.pitch = 0.28f;
            camera_.Reset(controller_.Position() + Vector3f(0.0f, 0.0f, targetAnchorHeight_));
        }

        // Click 3D viewport to engage relative mouse look (ignore clicks over ImGui windows/headers)
        const bool imguiWantsMouse = ImGui::GetCurrentContext() &&
            (ImGui::GetIO().WantCaptureMouse || ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow));
        if (!releasedThisFrame && !IsRelativeMouseMode() && !imguiWantsMouse &&
            input_.WasMouseButtonPressed(InputState::MouseButton::Left))
        {
            SetRelativeMouseMode(true);
        }

        if (IsRelativeMouseMode())
        {
            camera_.AddLookDelta(-input_.RawDeltaX() * mouseSensitivity_,
                input_.RawDeltaY() * mouseSensitivity_);
            camera_.AddZoomDelta(input_.WheelDelta());
        }
        else if (!imguiWantsMouse)
        {
            if (input_.IsMouseButtonDown(InputState::MouseButton::Right))
            {
                camera_.AddLookDelta(-input_.MoveDeltaX() * mouseSensitivity_,
                    input_.MoveDeltaY() * mouseSensitivity_);
            }
            camera_.AddZoomDelta(input_.WheelDelta());
        }

        const bool imguiWantsKeyboard = !IsRelativeMouseMode() &&
            ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard;
        CharacterMoveInput move{};
        move.cameraForwardXY = camera_.GetForwardXY();
        move.cameraRightXY = camera_.GetRightXY();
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
        controller_.Update(move, dt);
        locomotion_.Update(controller_, dt);
        camera_.Update(controller_.Position() + Vector3f(0.0f, 0.0f, targetAnchorHeight_), dt);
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

        vizMode_ = GetRenderVisualizationCVar();

        if (!model_.UpdateSkinning(skinningPass_, skinningShader_, locomotion_.JointMatrices(), error))
            return false;

        const Matrix4f charWorld = CharacterWorldMatrix();
        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        const Matrix4f view = camera_.GetViewMatrix();
        const Matrix4f proj = camera_.GetProjectionMatrix(aspect);
        Matrix4f viewProj;
        MatrixMultiply(viewProj, view, proj);
        Matrix4f invViewProj;
        MatrixInverse(invViewProj, viewProj);
        const Matrix4f clipToSky = camera_.GetClipToSkyMatrix(aspect);
        const Vector3f eye = camera_.GetEye();

        RtaoFrame rtaoFrame{};
        RtShadowFrame rtShadowFrame{};
        rtaoActiveLastFrame_ = false;
        rtShadowActiveLastFrame_ = false;
        const bool rtReady = device.SupportsRayTracing() &&
            charBlas_ && groundBlas_ && sceneTlas_ && gbufferProgram_ && groundGBufferProgram_;
        const bool wantRtao = rtReady && rtaoSettings_.enabled;
        const bool wantRtShadow = rtReady && shadowMode_ == ShadowMode::RayTraced;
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
                const bool gbufGroundOk = groundPass_.DrawGBuffer(*groundGBufferProgram_,
                    groundGbufView_, groundGbufMaterial_, groundGbufObject_,
                    groundGbufViewProj_, groundGbufWorld_, viewProj, eye);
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
                            width, height, rtaoSettings_, rtaoErr);
                        rtaoActiveLastFrame_ = static_cast<bool>(rtaoFrame);
                        if (!rtaoErr.empty())
                        {
                            rtaoStatusError_ = rtaoErr;
                            if (GLog)
                                GLog->Warning("RTAO frame skipped: %s", rtaoErr.c_str());
                        }
                        else if (rtaoActiveLastFrame_)
                        {
                            rtaoStatusError_.clear();
                        }
                    }

                    if (wantRtShadow && rtaoPass_.DepthTarget() && rtaoPass_.NormalTarget())
                    {
                        std::string rtShadowErr;
                        rtShadowFrame = rtShadowPass_.Execute(*assets_, *sceneTlas_,
                            *rtaoPass_.DepthTarget(), *rtaoPass_.NormalTarget(),
                            invViewProj, sunDirection_, width, height, rtShadowSettings_, rtShadowErr);
                        rtShadowActiveLastFrame_ = static_cast<bool>(rtShadowFrame);
                        if (!rtShadowErr.empty())
                        {
                            rtShadowStatusError_ = rtShadowErr;
                            if (GLog)
                                GLog->Warning("RT Shadow frame skipped: %s", rtShadowErr.c_str());
                        }
                        else if (rtShadowActiveLastFrame_)
                        {
                            rtShadowStatusError_.clear();
                        }
                    }
                }
            }
            if (!rtErr.empty())
            {
                if (wantRtao)
                    rtaoStatusError_ = rtErr;
                if (wantRtShadow)
                    rtShadowStatusError_ = rtErr;
                if (GLog)
                    GLog->Warning("RT pre-pass skipped: %s", rtErr.c_str());
            }
        }

        DirectionalShadowFrame shadowFrame;
        const bool useShadowMap = (shadowMode_ == ShadowMode::ShadowMap) ||
            (shadowMode_ == ShadowMode::RayTraced && !rtShadowActiveLastFrame_);
        if (useShadowMap)
        {
            const Vector3f p = controller_.Position();
            const Vector3f shadowCenter(p.x, p.y, 0.0f);
            AABB shadowBounds(
                shadowCenter + Vector3f(-shadowBoundsRadius_, -shadowBoundsRadius_, -0.5f),
                shadowCenter + Vector3f(shadowBoundsRadius_, shadowBoundsRadius_, 4.5f));
            const auto casters = model_.BuildShadowCasters(charWorld);
            if (!casters.empty())
            {
                std::string shadowErr;
                shadowFrame = shadowPass_.Render(shadowCasterShader_, shadowBounds, sunDirection_,
                    casters.data(), casters.size(), shadowErr, shadowTexelSnapping_);
                if (shadowFrame)
                {
                    shadowFrame.normalBias = shadowNormalBias_;
                    shadowFrame.depthBias = shadowDepthBias_;
                }
            }
        }

        device.SetViewport(0, 0, width, height);
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
            Color(0.0f, 0.0f, 0.0f, 1.0f));

        bool drawOk = true;
        auto drawScene = [&]
        {
            std::string sceneErr;
            const bool hdrOk = hdrScene_.Draw(width, height, &clipToSky, exposureEv_, bloom_, vizMode_, [&]
            {
                device.SetRasterizerState(RasterizerDesc{true, CullMode::Back, FillMode::Solid});
                if (!groundPass_.Draw(groundSettings_, viewProj, eye, sunDirection_, sunColor_,
                        sunIntensity_, shadowFrame, fogSettings_, rtaoFrame, rtShadowFrame, vizMode_, sceneErr))
                {
                    drawOk = false;
                    error = sceneErr;
                    return;
                }

                if (pViewProj_) charView_.Set(pViewProj_, viewProj);
                if (pLightDir_) charView_.Set(pLightDir_, sunDirection_);
                if (pLightInt_) charView_.Set(pLightInt_, sunIntensity_);
                if (pLightCol_) charView_.Set(pLightCol_, sunColor_);
                if (pCamPos_) charView_.Set(pCamPos_, eye);
                charShadow_.Apply(charView_, charMaterial_, shadowFrame);
                charFog_.Apply(charView_, fogSettings_);
                charRtao_.Apply(charView_, charMaterial_, rtaoFrame);
                charRtShadow_.Apply(charView_, charMaterial_, rtShadowFrame);
                charViz_.Apply(charView_, vizMode_);

                if (!model_.Draw(*pbrProgram_, charView_, charMaterial_, charObject_, pbrHandles_,
                        pWorld_, pNormal_, charWorld))
                {
                    drawOk = false;
                    error = "Character PBR draw failed.";
                }
            }, sceneErr);
            if (!hdrOk)
            {
                drawOk = false;
                error = sceneErr;
            }
        };

        std::string fxaaErr;
        const bool useFxaa = fxaaEnabled_ && vizMode_ == RenderVisualizationMode::Lit;
        if (!(useFxaa && postProcess_ &&
            postProcess_.TryDrawFxaa(width, height, {0, 0, width, height}, Color::BLACK, drawScene, fxaaErr)))
        {
            drawScene();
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
        ImGui::Separator();

        const auto& pos = controller_.Position();
        ImGui::Text("State: %s  |  Grounded: %s",
            LocomotionStateName(locomotion_.State()), controller_.IsGrounded() ? "Yes" : "No");
        ImGui::Text("Speed: %.2f m/s  |  Pos: (%.2f, %.2f, %.2f)",
            controller_.HorizontalSpeed(), pos.x, pos.y, pos.z);
        ImGui::Text("Controls: WASD Move | Shift Run | Space Jump | Wheel Zoom | R Reset");

        if (ImGui::CollapsingHeader("Character & Animations"))
        {
            ImGui::Text("Model: %s", loadedModelPath_.filename().u8string().c_str());
            ImGui::Text("Idle: %s", locomotion_.Clips().idleName.c_str());
            ImGui::Text("Walk: %s", locomotion_.Clips().walkName.c_str());
            ImGui::Text("Run : %s", locomotion_.Clips().runName.c_str());
            ImGui::Text("Jump: %s -> %s", locomotion_.Clips().jumpStartName.c_str(),
                locomotion_.Clips().jumpLoopName.c_str());
            ImGui::SliderFloat("Walk Speed", &controller_.config.walkSpeed, 1.0f, 4.0f);
            ImGui::SliderFloat("Run Speed", &controller_.config.runSpeed, 3.5f, 10.0f);
            ImGui::SliderFloat("Jump Speed", &controller_.config.jumpSpeed, 3.0f, 10.0f);
            if (ImGui::TreeNode("Loaded Clips"))
            {
                for (const auto& clip : allClips_)
                {
                    const char* src = clip.sourceFile.empty() ? "embedded" : clip.sourceFile.c_str();
                    ImGui::BulletText("%s (%.2fs, %zu joints, %s)",
                        clip.name.c_str(), clip.clip ? clip.clip->Duration() : 0.0,
                        clip.matchedJoints, src);
                }
                ImGui::TreePop();
            }
        }

        if (ImGui::CollapsingHeader("Render Visualization", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const int currentIndex = static_cast<int>(vizMode_);
            const char* currentLabel = RenderVisualizationModeLabel(vizMode_);
            if (ImGui::BeginCombo("View Mode", currentLabel))
            {
                for (int i = 0; i < static_cast<int>(RenderVisualizationMode::Count); ++i)
                {
                    const auto mode = static_cast<RenderVisualizationMode>(i);
                    const bool selected = (i == currentIndex);
                    if (ImGui::Selectable(RenderVisualizationModeLabel(mode), selected))
                    {
                        vizMode_ = mode;
                        SetRenderVisualizationCVar(vizMode_);
                    }
                    if (selected)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            if (vizMode_ == RenderVisualizationMode::RTAO && !rtaoActiveLastFrame_)
                ImGui::TextDisabled("RTAO inactive (outputs 1.0 white).");
        }

        if (ImGui::CollapsingHeader("Ray Tracing (RTAO)"))
        {
            if (GRenderDevice && GRenderDevice->SupportsRayTracing() && sceneTlas_)
            {
                ImGui::Checkbox("Enable RTAO", &rtaoSettings_.enabled);
                ImGui::SliderFloat("Radius (m)", &rtaoSettings_.radius, 0.05f, 4.0f, "%.2f");
                ImGui::SliderFloat("Bias", &rtaoSettings_.bias, 0.0005f, 0.05f, "%.4f");
                ImGui::SliderFloat("Intensity", &rtaoSettings_.intensity, 0.0f, 2.0f, "%.2f");
                ImGui::SliderFloat("Power", &rtaoSettings_.power, 0.5f, 4.0f, "%.2f");
                ImGui::SliderInt("Rays / Pixel", &rtaoSettings_.samplesPerPixel, 1, 16);
                ImGui::Checkbox("Denoise", &rtaoSettings_.denoiseEnabled);
                if (rtaoSettings_.denoiseEnabled)
                    ImGui::SliderInt("Denoise Passes", &rtaoSettings_.denoisePasses, 0, 3);
                if (!rtaoStatusError_.empty())
                    ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "%s", rtaoStatusError_.c_str());
            }
            else
            {
                ImGui::TextDisabled("RTAO unavailable (requires PC Vulkan with RT-capable GPU).");
                if (!rtaoStatusError_.empty())
                    ImGui::TextDisabled("%s", rtaoStatusError_.c_str());
            }
        }

        if (ImGui::CollapsingHeader("Shadows", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const bool rtAvailable = GRenderDevice && GRenderDevice->SupportsRayTracing() && sceneTlas_ != nullptr;
            static const char* const modeLabels[] = {"Off", "Shadow Map", "Ray Traced"};
            int modeIndex = static_cast<int>(shadowMode_);
            if (ImGui::Combo("Mode", &modeIndex, modeLabels, 3))
                shadowMode_ = static_cast<ShadowMode>(modeIndex);

            if (shadowMode_ == ShadowMode::RayTraced)
            {
                if (rtAvailable)
                {
                    ImGui::SliderFloat("Sun Angular Radius (deg)", &rtShadowSettings_.lightAngularRadiusDeg,
                        0.0f, 6.0f, "%.2f");
                    if (rtShadowSettings_.lightAngularRadiusDeg <= 0.001f)
                    {
                        ImGui::TextDisabled("0 deg = hard shadow (1 ray, denoise bypassed).");
                    }
                    else
                    {
                        ImGui::SliderInt("Shadow Rays / Pixel", &rtShadowSettings_.samplesPerPixel, 1, 16);
                        ImGui::Checkbox("Denoise RT Shadow", &rtShadowSettings_.denoiseEnabled);
                        if (rtShadowSettings_.denoiseEnabled)
                            ImGui::SliderInt("Shadow Denoise Passes", &rtShadowSettings_.denoisePasses, 0, 3);
                    }
                    ImGui::SliderFloat("Shadow Bias (m)", &rtShadowSettings_.bias, 0.0005f, 0.05f, "%.4f");
                    ImGui::SliderFloat("Max Distance (m)", &rtShadowSettings_.maxDistance, 5.0f, 200.0f, "%.1f");
                    if (!rtShadowStatusError_.empty())
                        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "%s", rtShadowStatusError_.c_str());
                }
                else
                {
                    ImGui::TextDisabled("RT Shadow unavailable; falling back to Shadow Map.");
                }
            }

            if (shadowMode_ == ShadowMode::ShadowMap || (shadowMode_ == ShadowMode::RayTraced && !rtAvailable))
            {
                ImGui::Text("Map Size: %ux%u", shadowPass_.GetMapSize(), shadowPass_.GetMapSize());
                ImGui::SliderFloat("Bounds Radius (m)", &shadowBoundsRadius_, 3.0f, 15.0f, "%.1f");
                ImGui::Checkbox("Texel Snapping", &shadowTexelSnapping_);
                ImGui::SliderFloat("Normal Bias (texels)", &shadowNormalBias_, 0.0f, 4.0f, "%.2f");
                ImGui::SliderFloat("Depth Bias", &shadowDepthBias_, 0.0f, 0.002f, "%.5f");
            }
        }

        if (ImGui::CollapsingHeader("Environment, Fog & Ground"))
        {
            ImGui::Checkbox("Atmosphere Fog", &fogSettings_.enabled);
            ImGui::SliderFloat("Fog Density", &fogSettings_.density, 0.0f, 0.03f, "%.4f");
            ImGui::SliderFloat("Fog Start (m)", &fogSettings_.startDistance, 0.0f, 60.0f);
            ImGui::SliderFloat("Fog Sky Blend", &fogSettings_.skyBlend, 0.0f, 1.0f);
            ImGui::SliderFloat("Exposure (EV)", &exposureEv_, -4.0f, 4.0f);
            ImGui::SliderFloat("Sun Intensity", &sunIntensity_, 0.2f, 8.0f);
            ImGui::Checkbox("FXAA", &fxaaEnabled_);
            ImGui::SliderFloat("Grid Strength", &groundSettings_.gridStrength, 0.0f, 1.0f);
            if (proceduralGroundTex_)
            {
                bool useTex = groundSettings_.proceduralTexture != nullptr && groundSettings_.textureBlend > 0.01f;
                if (ImGui::Checkbox("Procedural Texture Ground", &useTex))
                {
                    groundSettings_.proceduralTexture = useTex ? proceduralGroundTex_.get() : nullptr;
                    groundSettings_.textureBlend = useTex ? 0.65f : 0.0f;
                }
            }
        }
        ImGui::End();
    }

    void SimulatePreviewPose(const std::string& pose)
    {
        controller_.Reset(Vector3f::ZERO, -Mathf::HALF_PI);
        locomotion_.Reset();
        camera_.yaw = -Mathf::HALF_PI + 0.55f;
        camera_.pitch = 0.24f;
        camera_.Reset(controller_.Position() + Vector3f(0.0f, 0.0f, targetAnchorHeight_));

        CharacterMoveInput move{};
        move.cameraForwardXY = camera_.GetForwardXY();
        move.cameraRightXY = camera_.GetRightXY();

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
        controller_.Reset(Vector3f::ZERO, -Mathf::HALF_PI);
        locomotion_.Reset();
        camera_.Reset(controller_.Position() + Vector3f(0.0f, 0.0f, targetAnchorHeight_));

        // 1. Idle frames
        CharacterMoveInput idleInput{};
        idleInput.cameraForwardXY = camera_.GetForwardXY();
        idleInput.cameraRightXY = camera_.GetRightXY();
        for (int i = 0; i < 12; ++i)
            StepCharacterAndCamera(FixedDt, idleInput);

        // 2. Walk forward
        CharacterMoveInput walkInput = idleInput;
        walkInput.moveForward = 1.0f;
        for (int i = 0; i < 35; ++i)
            StepCharacterAndCamera(FixedDt, walkInput);
        const float walkDist = Vector3f(controller_.Position().x, controller_.Position().y, 0.0f).Length();
        if (walkDist < 0.8f || locomotion_.State() != LocomotionState::Walk)
            return Fail("Smoke failed: walk state or displacement invalid.");

        // 3. Sprint run
        CharacterMoveInput runInput = walkInput;
        runInput.sprint = true;
        for (int i = 0; i < 40; ++i)
            StepCharacterAndCamera(FixedDt, runInput);
        const float runDist = Vector3f(controller_.Position().x, controller_.Position().y, 0.0f).Length();
        if (runDist <= walkDist + 1.5f || locomotion_.State() != LocomotionState::Run)
            return Fail("Smoke failed: run state or displacement invalid.");

        // 4. Jump apex & landing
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

        // Validate finite bone matrices
        for (const auto& mat : locomotion_.JointMatrices())
        {
            for (float v : mat.m)
            {
                if (!std::isfinite(v))
                    return Fail("Smoke failed: non-finite joint matrix.");
            }
        }

        // Render final verification frame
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
    InputState input_;
    ThirdPersonCamera camera_;
    CharacterController controller_;
    CharacterLocomotion locomotion_;

    std::unique_ptr<IShaderAssetLibrary> assets_;
    std::shared_ptr<const ShaderAsset> skinningShader_;
    std::shared_ptr<const ShaderAsset> shadowCasterShader_;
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
    RenderVisualizationMode vizMode_ = RenderVisualizationMode::Lit;

    RtaoPass rtaoPass_;
    RtaoSettings rtaoSettings_;
    RtShadowPass rtShadowPass_;
    RtShadowSettings rtShadowSettings_;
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
    EnvironmentSettings envSettings_;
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
    InfiniteGroundSettings groundSettings_;
    FogSettings fogSettings_;
    BloomSettings bloom_{};

    Vector3f sunDirection_{0.45f, -0.55f, 0.70f};
    Vector3f sunColor_{1.0f, 0.96f, 0.89f};
    float sunIntensity_ = 2.6f;
    float exposureEv_ = -0.3f;
    float targetAnchorHeight_ = 1.25f;
    float mouseSensitivity_ = 0.0028f;
    float smoothedMs_ = 16.67f;

    ShadowMode shadowMode_ = ShadowMode::ShadowMap;
    float shadowBoundsRadius_ = 4.5f;
    bool shadowTexelSnapping_ = true;
    float shadowNormalBias_ = 1.5f;
    float shadowDepthBias_ = 0.00025f;
    bool fxaaEnabled_ = true;
    bool showHud_ = true;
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
            {
                const auto v = nextValue();
                options.previewPose = fs::path(v).u8string();
            }
            else if (arg == L"--viz")
            {
                const auto v = nextValue();
                const std::string token = fs::path(v).u8string();
                RenderVisualizationMode mode{};
                if (!ParseRenderVisualizationMode(token, mode))
                    throw std::runtime_error("Invalid --viz mode.");
                options.vizOverride = mode;
            }
            else if (arg == L"--rtao")
            {
                const auto v = nextValue();
                if (v == L"on" || v == L"1" || v == L"true")
                    options.rtaoOverride = true;
                else if (v == L"off" || v == L"0" || v == L"false")
                    options.rtaoOverride = false;
                else
                    throw std::runtime_error("Expected --rtao on|off.");
            }
            else if (arg == L"--shadow")
            {
                const auto v = nextValue();
                if (v == L"off" || v == L"0" || v == L"none")
                    options.shadowOverride = ShadowMode::Off;
                else if (v == L"shadowmap" || v == L"map" || v == L"sm")
                    options.shadowOverride = ShadowMode::ShadowMap;
                else if (v == L"rt" || v == L"raytraced" || v == L"ray-traced")
                    options.shadowOverride = ShadowMode::RayTraced;
                else
                    throw std::runtime_error("Expected --shadow off|shadowmap|rt.");
            }
            else if (arg == L"--agent-pipe" || arg == L"--ipc-pipe")
                options.agentPipe = nextValue();
            else if (arg == L"--agent-mode")
            {
                const auto v = nextValue();
                if (v == L"readonly")
                    options.agentReadOnly = true;
                else if (v == L"dev")
                    options.agentReadOnly = false;
                else
                    throw std::runtime_error("Expected --agent-mode readonly|dev.");
            }
            else if (arg == L"--headless")
                options.headless = true;
            else if (arg == L"--help")
            {
                std::cout << "CharacterSample --renderer dx11|vulkan [--model FILE.glb] [--anim-dir DIR]\n"
                             "  [--width W --height H] [--smoke] [--pose idle|walk|run|jump] [--png FILE]\n"
                             "  [--viz MODE] [--rtao on|off] [--shadow off|shadowmap|rt]\n"
                             "  [--agent-pipe NAME] [--agent-mode readonly|dev] [--headless]\n";
                return EXIT_SUCCESS;
            }
            else
            {
                throw std::runtime_error("Unknown command line argument. Use --help.");
            }
        }

        CharacterSampleApp app(options);
        WindowsApplicationOptions window;
        window.title = L"AuroraEngine CharacterSample";
        window.width = static_cast<int>(options.width);
        window.height = static_cast<int>(options.height);
        window.rendererOverride = options.renderer;
        window.headless = options.headless;
        AgentServer agentServer;
        AgentPipeOptions agentPipe;
        CharacterSampleApp::AgentBindingGuard agentBinding;
        if (options.Offscreen())
        {
            window.captureFrame = [&] { return app.RunOffscreen(); };
        }
        else if (!options.agentPipe.empty())
        {
            agentServer.SetMode(options.agentReadOnly ? AgentMode::ReadOnly : AgentMode::Dev);
            agentBinding = app.RegisterAgentSupport(agentServer);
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
