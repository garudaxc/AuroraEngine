#include "Core/stdheader.h"
#include "Render/Pipeline/SceneRenderer.h"

#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/Pipeline/FrameComposer.h"
#include "Render/PostProcess/HdrScene.h"
#include "Render/Environment/PhysicalSky.h"
#include "Render/Visibility/HiZPass.h"
#include "Render/Environment/CloudBake.h"
#include "Render/Ocean/OceanRenderer.h"
#include "Core/SimulationControl.h"
#include "Render/Environment/AtmosphereLayout.h"
#include "Render/Pipeline/SceneDynamicRenderer.h"
#include "Render/Particles/SceneParticlePass.h"
#include "Render/Particles/ParticleEffectPass.h"
#include "Render/Characters/SceneSkinnedPass.h"
#include "Render/Terrain/TerrainRenderer.h"
#include "Render/Pipeline/ViewTimings.h"
#include "Render/RHI/RenderProfile.h"
#include "Render/Reflections/ReflectionView.h"
#if !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
#include "Render/Reflections/ReflectionPyramid.h"
#endif
#include "Shader/ShaderAsset.h"

#include <algorithm>
#include <limits>
#include <cmath>

namespace Aurora
{
namespace
{
// C++ destroys members in reverse declaration order. In particular, the HDR
// sky and material bindings borrow textures owned by the environment.
struct SceneLighting
{
    StudioEnvironment environment;
    HdrScene hdr;
    InfiniteGroundPass ground;
    std::unique_ptr<SceneSkinnedPass> skinned;
};

struct RenderFrame
{
    const SceneViewRequest& view;
    ExtractedRenderScene scene;
    const PostProcessComponent& post;
    const SceneSkin* skin;
    const SceneDrawSource* source;
    FrameResult& result;
    ScopedSceneCounters counters;
    RenderVisualizationMode viz;
    ImageSettings image;
    unsigned sceneWidth = 0, sceneHeight = 0;
    ExternalNodeRenderState actor, external;
    const ModelComponent* skinModel = nullptr;
    DirectionalShadowFrame shadow;
    ShadowCascadeSet cascadeFit;
    std::vector<ExtractedModelDraw> cascadeOnly;
    std::string cascadeFallback;
    RtaoFrame ao;
    RtShadowFrame rt;
    bool visible = false, showGround = false, showSky = false, localShadows = false;
    std::unique_ptr<ExtractedRenderScene> mirror;
    ReflectionView planar;
    bool ssr = false, ssrApplied = false;
    unsigned mirrorDraws = 0;
    std::string reflectionFallback;

    RenderFrame(const SceneViewRequest& request, ExtractedRenderScene&& extracted,
        const PostProcessComponent& pp, const SceneSkin* pose, const SceneDrawSource* extra, FrameResult& output)
        : view(request), scene(std::move(extracted)), post(pp), skin(pose), source(extra), result(output),
          counters(request.observer != nullptr), viz(pp.visualizationMode_)
    {
        if (source)
            external = source->node;
    }

    bool Fail(const char* stage, const std::string& message)
    {
        result.stage = stage;
        result.error = message.empty() ? std::string(stage) + " failed." : message;
        return false;
    }
};

bool MakeEnvironment(StudioEnvironment& environment, const ExtractedRenderScene& scene, std::string& error)
{
    if (!scene.environment)
        return environment.Create(error);
    const auto& component = *scene.environment;
    if (component.mode_ == SceneEnvironmentMode::Hdri && !component.hdrPath_.empty())
        return environment.CreateFromHdr(std::filesystem::u8path(component.hdrPath_), error,
            std::filesystem::u8path(component.diffuseHdrPath_), component.diffuseGain_, component.radianceGain_);
    auto settings = component.settings_;
    if (scene.hasPrimaryLight)
        settings.sunDirection = scene.primaryLight.directionToLight;
    if (settings.sunDirection.LengthSQ() > 1e-6f)
        settings.sunDirection.Normalize();
    return environment.Create(settings, error);
}
} // namespace

struct SceneRenderer::State
{
    IShaderAssetLibrary* assets = nullptr;
    TextureGenerator* textures = nullptr;
    RendererConfig config;
    std::uint64_t generation = 0;
    // A snapshot can outlive this State. Check the weak token before using any pass.
    std::shared_ptr<std::uint64_t> current = std::make_shared<std::uint64_t>(0);
    PhysicalSky sky;
    std::unique_ptr<SceneLighting> lighting;
    std::unique_ptr<DirectionalShadowPass> shadows;
    std::shared_ptr<const ShaderAsset> caster, instancedCaster;
    ShadowDepthProgram maskedCaster;
    LocalShadowAtlas localShadows;
    SceneDynamicRenderer dynamic;
    TerrainRenderer terrain;
    SceneParticlePass particles;
    ParticleEffectPass effects;
    HiZPass hiZ;
    CloudBake clouds;
    OceanRenderer ocean;
    ViewTimings timings;
    ClusteredLighting clusters;
    ClusteredLighting mirrorClusters;
    std::unique_ptr<RenderTarget> mirrorColor, mirrorDepth;
#if !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
    ReflectionPyramid mirrorPyramid, screenPyramid;
#endif
    std::unique_ptr<GPUShaderObject> mirrorFilter;
    std::unique_ptr<Texture> coarseMirror;
    bool FilterMobileMirror(unsigned width, unsigned height);
    PostProcess post;
    std::string fxaaError, hiZError;

    ~State()
    {
        current.reset();
        particles.Reset();
        effects.Reset();
        terrain.Reset();
        hiZ.Reset();
        dynamic.Reset();
    }

    // Hosts with a custom environment or private PBR shaders retain their own bindings.
    bool UsesSceneLighting() const { return config.followEnvironment && !config.buildEnvironment; }

    TextureGenerator* EffectTextures(const ExtractedRenderScene& frame)
    {
        return textures || frame.effects.empty() ? textures : dynamic.ResolveTextureGenerator();
    }
    bool Rebuild(const ExtractedRenderScene& scene, SkinnedModel* model, std::string& error);
    bool Prepare(Scene& scene, RenderFrame& frame);
    void Depth(RenderFrame& frame);
    bool Shadows(Scene& scene, RenderFrame& frame);
    bool Cull(RenderFrame& frame);
    bool DrawObjects(RenderFrame& frame);
    void SelectReflections(Scene& scene, RenderFrame& frame);
    bool DrawMirror(RenderFrame& frame);
    bool DrawTranslucent(RenderFrame& frame);
    bool Submit(RenderFrame& frame, const SceneDrawSource::Draw& draw);
    bool Compose(RenderFrame& frame);
    void Publish(RenderFrame& frame);
};

// Node IDs, terrain revisions and instance buffers can all repeat across
// scenes. Keep a separate renderer state until *all* required inputs succeed.
// Only the content-addressed surface scheduler is shared.
struct SceneRenderer::Candidate
{
    explicit Candidate(Scene& scene, SceneDynamicRenderer& live) : source(&scene), warmup{live} {}
    Scene* source;
    SceneRenderer renderer;
    SceneDynamicRenderer::Warmup warmup;
    ExtractedRenderScene frame;
    enum class Step { Skin, Sky, Ocean, Particles, Effects, Resources };
    Step step = Step::Skin;
    bool ready = false;
};

SceneRenderer::SceneRenderer() : state_(std::make_unique<State>()) {}
SceneRenderer::~SceneRenderer() = default;
void SceneRenderer::Reset()
{
    DiscardCandidate();
    state_ = std::make_unique<State>();
}
bool SceneRenderer::RayTracingReady() const
{
    return state_->lighting && state_->lighting->skinned && state_->lighting->skinned->RayTracingReady();
}
bool SceneRenderer::HdrAvailable() const { return state_->lighting && state_->lighting->hdr; }
StudioEnvironment& SceneRenderer::Environment() { return state_->lighting->environment; }
SceneDynamicRenderer& SceneRenderer::Dynamic() { return state_->dynamic; }
TerrainRenderer& SceneRenderer::Terrain() const { return state_->terrain; }
SceneParticlePass& SceneRenderer::Particles() { return state_->particles; }
void SceneRenderer::Update(float dt) { state_->particles.Update(dt); }
void SceneRenderer::Update(Scene& scene, float dt)
{
    Update(dt);
    const auto* ids = scene.ComponentNodes("ParticleEffect");
    if (!ids) return;
    for (const auto id : *ids)
    {
        auto* node = scene.FindById(id);
        if (!node || !node->IsActiveInHierarchy()) continue;
        auto* effect = node->GetComponent<ParticleEffectComponent>();
        if (effect && effect->IsEnabled()) effect->Advance(dt);
    }
}
void SceneRenderer::SetTextureGenerator(TextureGenerator* textures)
{
    state_->textures = textures;
    state_->dynamic.SetTextureGenerator(textures);
}

bool SceneRenderer::State::Rebuild(const ExtractedRenderScene& scene, SkinnedModel* model, std::string& error)
{
    auto next = std::make_unique<SceneLighting>();
    if (config.requireHdr || assets->Contains(HdrScene::SkyShaderId) || assets->Contains(HdrScene::TonemapShaderId))
    {
        const auto& create = config.buildEnvironment;
        if (!(create ? create(next->environment, scene, error) : MakeEnvironment(next->environment, scene, error)) ||
            !next->hdr.Create(*assets, next->environment.Radiance(), error))
            return false;
        if (config.ground && !next->ground.Create(*assets, next->environment, error))
            return false;
    }
    if (model)
    {
        next->skinned = std::make_unique<SceneSkinnedPass>();
        if (!next->skinned->Create(*assets, *model, next->environment, next->ground, error))
            return false;
    }
    lighting.swap(next);
    sky.Invalidate();
    if (config.followEnvironment && scene.mutableEnvironment)
        scene.mutableEnvironment->ConsumeEnvironmentDirty();
    return true;
}

bool SceneRenderer::Initialize(IShaderAssetLibrary& assets, Scene& scene, std::string& error,
    const RendererConfig& config)
{
    error.clear();
    if (!GRenderDevice)
    {
        error = "No render device.";
        return false;
    }
    auto next = std::make_unique<State>();
    next->assets = &assets;
    next->generation = GRenderDevice->GetDeviceGeneration();
    next->config = config;
    if (!next->Rebuild(ExtractRenderScene(scene, 1.0f, {false}), nullptr, error))
        return false;
    next->shadows = std::make_unique<DirectionalShadowPass>(config.shadowSize);
    if (config.requireHdr || assets.Contains(DirectionalShadowPass::CasterShaderId))
    {
        next->caster = assets.Load(DirectionalShadowPass::CasterShaderId, error);
        if (!next->caster) return false;
        std::string optional;
        next->instancedCaster = assets.Load(DirectionalShadowPass::InstancedCasterShaderId, optional);
    }
    if (!next->dynamic.Initialize(assets, error))
    {
        if (config.requireHdr) return false;
        if (GLog) GLog->Warning("Dynamic scene shaders unavailable: %s", error.c_str());
        error.clear();
    }
    if (!config.texturePack.empty()) next->dynamic.SetTexturePackPath(config.texturePack);
    if (!config.surfaceLibrary.empty()) next->dynamic.SetSurfaceLibrary(config.surfaceLibrary);
    if (config.terrain && !next->terrain.Initialize(assets, error)) return false;
    if (config.hiZ) next->hiZ.Initialize(assets, next->hiZError);
    if (assets.Contains(PostProcess::FxaaShaderId)) next->post.Create(assets, next->fxaaError);
    DiscardCandidate();
    state_.swap(next);
    return true;
}

bool SceneRenderer::PrepareCandidate(Scene& staged, bool& ready, nlohmann::json& progress,
    std::string& error, SkinnedModel* model)
try
{
    GA_PROFILE_SCOPE_CAT("SceneRenderer::PrepareCandidate", ProfileCategory::Render);
    ready = false;
    error.clear();
    if (!GRenderDevice || !state_->assets || state_->generation != GRenderDevice->GetDeviceGeneration())
    {
        error = "Render device changed while preparing scene.";
        return false;
    }
    if (!candidate_)
    {
        progress = {{"stage", "renderer"}};
        candidate_ = std::make_unique<Candidate>(staged, state_->dynamic);
        auto& next = candidate_->renderer;
        if (!next.Initialize(*state_->assets, staged, error, state_->config)) return false;
        next.SetTextureGenerator(state_->textures);
        unsigned width = 0, height = 0;
        GRenderDevice->GetFrameBufferSize(width, height);
        auto& frame = candidate_->frame;
        // Gather the whole active scene exactly once. Offscreen models must
        // also be resident when the user moves the camera after loading.
        frame = ExtractRenderScene(staged, width && height ? float(width) / height : 1.f, {false});
        if (!frame.hasCamera)
        {
            error = "Candidate scene has no active camera.";
            return false;
        }
        if ((!frame.terrains.empty() && !next.Terrain().IsInitialized()) ||
            (!frame.dynamicModels.empty() && !next.Dynamic().IsInitialized()))
        {
            error = "Candidate requires unavailable terrain or dynamic shaders.";
            return false;
        }
        const PostProcessComponent defaults;
        ResolveViewLights(staged, frame, frame.postProcess ? *frame.postProcess : defaults,
            next.state_->UsesSceneLighting() && next.HdrAvailable());
        progress["models"] = frame.dynamicModels.size();
        progress["terrains"] = frame.terrains.size();
        return true;
    }
    auto& pending = *candidate_;
    if (pending.source != &staged)
    {
        error = "Discard the previous scene candidate before preparing another.";
        return false;
    }
    auto& next = *pending.renderer.state_;
    auto& frame = pending.frame;
    auto& warmup = pending.warmup;
    progress = {{"stage", "terrain"}, {"models", frame.dynamicModels.size()}, {"terrains", frame.terrains.size()}};
    if (pending.ready)
    {
        progress["stage"] = "ready";
        ready = true;
        return true;
    }
    if (next.terrain.IsInitialized() && !next.terrain.Prepare(frame, false, error, true))
        return false;
    const auto terrainsReady = static_cast<std::size_t>(std::count_if(frame.terrains.begin(), frame.terrains.end(),
        [](const auto& draw) { return draw.ready && draw.terrain->buildState_ == "ready"; }));
    progress["terrains_ready"] = terrainsReady;
    progress["stage"] = "meshes_and_surfaces";
    if (next.dynamic.IsInitialized())
    {
        if (!next.dynamic.Prepare(frame, error, nullptr, nullptr, &warmup)) return false;
    }
    else warmup.ready = true;
    progress["models_ready"] = warmup.models;
    progress["surfaces"] = warmup.surfaces;
    progress["surfaces_ready"] = warmup.readySurfaces;
    const auto stats = next.dynamic.SurfaceStats();
    progress["surface_bytes"] = stats.value("used_bytes", uint64_t{});
    progress["surface_peak_bytes"] = stats.value("peak_bytes", uint64_t{});
    progress["surface_budget_bytes"] = stats.value("budget_bytes", uint64_t{});
    progress["surface_frame_upload_bytes"] = stats.value("frame_upload_bytes", uint64_t{});
    progress["surface_frame_dispatches"] = stats.value("frame_dispatches", uint64_t{});
    progress["vertex_upload_bytes"] = stats.value("vertex_upload_bytes", uint64_t{});
    progress["geometry_bytes"] = next.dynamic.ResidentGeometryBytes();
    progress["live_geometry_bytes"] = state_->dynamic.ResidentGeometryBytes();
    progress["geometry_frame_upload_bytes"] = warmup.frameGeometryUpload;
    progress["terrain_bytes"] = next.terrain.GetLastFrameStats().vramBytes;
    progress["live_terrain_bytes"] = state_->terrain.GetLastFrameStats().vramBytes;

    // Spread independent initialization passes over resource frames. Their
    // clocks stay at time zero regardless of the number of loading frames.
    using Step = Candidate::Step;
    if (pending.step == Step::Skin)
    {
        progress["stage"] = "skin";
        if (model && !pending.renderer.PrepareSkin(*model, error)) return false;
        pending.step = Step::Sky;
        if (model) return true;
    }
    if (pending.step == Step::Sky)
    {
        progress["stage"] = "sky";
        if (!next.sky.Prepare(*next.assets, frame,
                pending.renderer.HdrAvailable() && next.UsesSceneLighting(), error))
            return false;
        next.lighting->environment.SetPhysicalSky(next.sky.Active() ? &next.sky : nullptr);
        next.clouds.Prepare(*next.assets, frame, next.sky);
        const auto sky = next.sky.Stats();
        const auto clouds = next.clouds.Stats();
        if (sky.at("requested").get<bool>() && !next.sky.Active() && sky.at("fallback") != "disabled")
        {
            error = "Physical sky: " + sky.at("fallback").get<std::string>();
            return false;
        }
        if (clouds.at("requested").get<bool>() && !next.clouds.Map() &&
            clouds.at("cloud_fallback") != "disabled_by_quality" && sky.at("fallback") != "disabled")
        {
            error = "Clouds: " + clouds.at("cloud_fallback").get<std::string>();
            return false;
        }
        pending.step = Step::Ocean;
        if (next.sky.Active()) return true;
    }
    if (pending.step == Step::Ocean)
    {
        progress["stage"] = "ocean";
        if (frame.ocean && OceanRenderer::Enabled() &&
            !next.ocean.Prepare(*next.assets, frame, next.config.oceanDetail, 0.0, error))
            return false;
        pending.step = Step::Particles;
        if (frame.ocean) return true;
    }
    if (pending.step == Step::Particles)
    {
        progress["stage"] = "particles";
        if (!next.particles.Prepare(frame, *next.assets, next.textures, next.config.particleDensity, error))
            return false;
        pending.step = Step::Effects;
        if (frame.particles && !frame.effects.empty()) return true;
    }
    if (pending.step == Step::Effects)
    {
        // Live editing tolerates a bad mask and skips the affected layer.
        // Require every layer to be ready before replacing the live scene.
        progress["stage"] = "vfx";
        progress["effects"] = frame.effects.size();
        if (!next.effects.Prepare(frame, *next.assets, next.EffectTextures(frame), next.config.effectDirectory, error) ||
            !next.effects.CheckReady(staged, error))
            return false;
        pending.step = Step::Resources;
    }
    ready = pending.ready = warmup.ready && terrainsReady == frame.terrains.size();
    progress["stage"] = ready ? "ready" : !warmup.ready ? "meshes_and_surfaces" : "terrain";
    return true;
}
catch (const std::exception& e)
{
    error = e.what();
    ready = false;
    return false;
}

std::shared_ptr<const TerrainCpuField> SceneRenderer::CandidateTerrainField(const SceneNode& node) const
{
    if (!candidate_ || candidate_->source != node.OwnerScene()) return {};
    return candidate_->renderer.Terrain().GetCpuField(node);
}

void SceneRenderer::CommitCandidate()
{
    if (!candidate_ || !candidate_->ready) return;
    state_.swap(candidate_->renderer.state_);
    DiscardCandidate();
}

void SceneRenderer::DiscardCandidate()
{
    candidate_.reset();
}

bool SceneRenderer::CheckSceneReady(const Scene& scene, std::string& error) const
{
    error.clear();
    if (!GRenderDevice || !state_->assets || state_->generation != GRenderDevice->GetDeviceGeneration())
    {
        error = "Scene renderer is unavailable or its device changed.";
        return false;
    }
    // Extraction can flush the spatial index and generate instance data.
    // Inspect the components directly without changing the live frame.
    scene.VisitPreOrder([&](const SceneNode& node) {
        if (!error.empty() || !node.IsActiveInHierarchy()) return;
        const auto* terrain = node.GetComponent<TerrainComponent>();
        if (terrain && terrain->IsEnabled() && terrain->visible_ &&
            (terrain->buildState_ != "ready" || !state_->terrain.GetCpuField(node)))
        {
            error = node.Path() + ": terrain or its texture layers are not ready.";
            return;
        }
        const auto* model = node.GetComponent<ModelComponent>();
        if (model && model->IsEnabled() && model->visible_ &&
            !state_->dynamic.CheckMaterials(*model, scene.ProceduralAssets(), error))
            error = node.Path() + ": " + error;
    });
    return error.empty() && state_->effects.CheckReady(scene, error);
}

bool SceneRenderer::PrepareSkin(SkinnedModel& model, std::string& error)
{
    if (!state_->lighting)
    {
        error = "Initialize the scene renderer before attaching a skinned model.";
        return false;
    }
    auto& data = *state_->lighting;
    if (data.skinned && data.skinned->Matches(model)) return true;
    auto next = std::make_unique<SceneSkinnedPass>();
    if (!next->Create(*state_->assets, model, data.environment, data.ground, error)) return false;
    data.skinned.swap(next);
    return true;
}

bool SceneRenderer::State::Prepare(Scene& scene, RenderFrame& f)
{
    GA_PROFILE_SCOPE_CAT("SceneRenderer::Prepare", ProfileCategory::Render);
    auto& frame = f.scene;
    auto& result = f.result;
    if (config.followEnvironment && frame.mutableEnvironment && frame.mutableEnvironment->IsEnvironmentDirty())
    {
        if (!Rebuild(frame, f.skin ? &f.skin->model : nullptr, result.environmentFallback) && GLog)
            GLog->Warning("Retaining previous environment: %s", result.environmentFallback.c_str());
    }

    std::string error;
    if (config.useVisualizationCVar && f.viz == RenderVisualizationMode::Lit)
        f.viz = GetRenderVisualizationCVar();
    const unsigned quality = ShadowCascadeQuality();
    if (f.post.csm_.enabled)
    {
        if (f.post.shadowMode_ == SceneShadowMode::Off) f.cascadeFallback = "shadow_off";
        else if (!frame.primaryLightCastsShadow) f.cascadeFallback = "no_shadow_sun";
        else if (!UsesSceneLighting()) f.cascadeFallback = "custom_environment";
        else if (!quality) f.cascadeFallback = "quality_disabled";
        else if (!f.view.FullViewport()) f.cascadeFallback = "subviewport";
        else if (f.view.hdr == HdrPolicy::Disabled || !lighting->hdr) f.cascadeFallback = "no_hdr";
        else if (f.viz != RenderVisualizationMode::Lit && f.viz != RenderVisualizationMode::Shadow &&
                 f.viz != RenderVisualizationMode::CsmLevel && f.viz != RenderVisualizationMode::CsmBlend &&
                 f.viz != RenderVisualizationMode::DirectLighting) f.cascadeFallback = "visualization";
        else
        {
            const bool low = quality == 1;
            const float distance = low ? (std::min)(100.0f, f.post.csm_.distanceM) : f.post.csm_.distanceM;
            if (!FitShadowCascades(frame.camera, frame.primaryLight.directionToLight, distance,
                    low ? 2u : 4u, ShadowCascadeTileSize(quality), f.cascadeFit))
                f.cascadeFallback = "invalid_shadow_frustum";
            else
            {
                f.cascadeFit.debugMode = f.viz == RenderVisualizationMode::CsmLevel ? 1u :
                    f.viz == RenderVisualizationMode::CsmBlend ? 2u :
                    f.viz == RenderVisualizationMode::Lit ? ShadowCascadeDebugMode() : 0u;
            }
        }
    }
    // Prepare off-camera blockers too, before dynamic geometry is uploaded.
    // One query covers both the sun and any selected projectors.
    AABB volume = f.cascadeFit.casterBounds;
    if (f.post.localShadowSize_ && frame.lighting.modern && frame.lighting.requested &&
        frame.lighting.fallback.empty() && frame.lighting.localShadows && f.post.shadowMode_ != SceneShadowMode::Off)
    {
        for (const auto& item : frame.lighting.candidates)
        {
            if (item.slot < 0 || !item.castsShadow ||
                (item.light.type != LightType::Box && item.light.type != LightType::Spot)) continue;
            f.localShadows = true;
            const auto sphere = item.light.BoundingSphere();
            const Vector3f center(sphere.x, sphere.y, sphere.z), r(sphere.w, sphere.w, sphere.w);
            volume.Merge(center - r);
            volume.Merge(center + r);
        }
        if (f.localShadows && !f.cascadeFit.count && frame.primaryLightCastsShadow)
        {
            const auto sunBounds = frame.DirectionalShadowBounds(f.external.worldBounds);
            if (SceneSpatialIndex::IsValidBounds(sunBounds)) volume.Merge(sunBounds);
        }
    }
    if ((f.localShadows || f.cascadeFit.count) && SceneSpatialIndex::IsValidBounds(volume))
        f.cascadeOnly = ExtractShadowOnlyModels(scene, volume, frame);
    SelectReflections(scene, f);
    if (dynamic.IsInitialized() && !dynamic.Prepare(frame, error, &f.cascadeOnly,
            f.mirror ? &f.mirror->dynamicModels : nullptr))
        return f.Fail("dynamic", error);
    if (!dynamic.IsInitialized() && !frame.dynamicModels.empty())
        return f.Fail("dynamic", "Dynamic scene shaders are missing.");
    if (!terrain.IsInitialized() && !frame.terrains.empty())
        return f.Fail("terrain", "Terrain is unavailable in this view.");
    if (terrain.IsInitialized() && !terrain.Prepare(frame, f.view.synchronousTerrain, error))
    {
        result.recoverable = true;
        return f.Fail("terrain", error);
    }
    if (!frame.terrains.empty() && config.onTerrainPrepared && !config.onTerrainPrepared(error))
    {
        result.recoverable = true;
        return f.Fail("terrain_sync", error);
    }

    if (f.skin)
    {
        const auto* node = scene.FindById(f.skin->node);
        const auto* model = node ? node->GetComponent<ModelComponent>() : nullptr;
        if (model && model->source_ != ModelSource::External && model->source_ != ModelSource::GltfSkinned)
            return f.Fail("skin", "A skinned node cannot also use the dynamic model path.");
        f.visible = model && model->IsEnabled() && model->visible_ && node->IsActiveInHierarchy();
        f.skinModel = model;
        f.actor.nodeId = f.skin->node;
        f.actor.pathType = f.skin->pathType;
        f.actor.ready = f.skin->model.GeometryBuffer() != nullptr;
        f.actor.castsShadow = f.visible && model->castShadow_;
        f.actor.receivesShadow = f.visible && model->receiveShadow_;
        if (f.visible && !lighting->skinned->Prepare(*f.skin, error))
            return f.Fail("skinning", error);
    }
    if (!particles.Prepare(frame, *assets, textures, config.particleDensity, error))
        return f.Fail("particles", error);

    f.showSky = f.view.showSky.value_or(!frame.environment || frame.environment->showSky_);
    if (!OceanRenderer::Enabled() || f.viz != RenderVisualizationMode::Lit)
        frame.ocean = nullptr;
    f.showGround = lighting->ground && frame.terrains.empty() && !frame.ocean &&
        (!frame.environment || frame.environment->infiniteGroundEnabled_);
    const bool linear = f.view.linearPass || f.showSky || f.showGround || f.visible || frame.particles || frame.ocean ||
        !frame.effects.empty() || !frame.terrains.empty() || !frame.dynamicModels.empty() || dynamic.HasGpuDrivenBatches() ||
        (f.source && (f.source->beforeDynamic || f.source->afterDynamic || f.source->transparent));
    result.hdr = lighting->hdr && (f.view.hdr == HdrPolicy::Required ||
        (linear && f.view.hdr == HdrPolicy::Automatic));
    if (f.view.hdr == HdrPolicy::Required && !result.hdr)
        return f.Fail("hdr", "HDR resources are missing.");

    if (result.hdr && f.viz == RenderVisualizationMode::Lit)
        f.image = f.view.image.Sanitized();
    if (f.view.linearPass)
    {
        if (!result.hdr || f.viz != RenderVisualizationMode::Lit)
            return f.Fail("image", "A linear composite requires lit HDR rendering.");
        f.image.sampleDepth = true;
    }
    if (f.image.NeedsDepth() && !f.view.FullViewport())
        return f.Fail("image", "Image depth and supersampling require a full viewport.");
    f.sceneWidth = f.image.Scaled(f.view.width);
    f.sceneHeight = f.image.Scaled(f.view.height);
    if (f.image.NeedsDepth())
    {
        const auto maxEdge = GRenderDevice->GetCapabilities().maxTexture2DSize;
        if (maxEdge && (f.sceneWidth > maxEdge || f.sceneHeight > maxEdge))
            return f.Fail("image", "Scaled HDR image exceeds the device texture limit.");
    }

    // The two-instance TLAS currently represents a skinned subject and a flat
    // receiver only. Never use its depth or shadows for a terrain or subview.
    const char* reason = !frame.terrains.empty() ? "terrain" : !f.view.FullViewport() ? "subviewport" :
        !f.visible ? "no_subject" : !f.showGround ? "no_ground" :
        !f.actor.castsShadow ? "subject_shadow_disabled" : nullptr;
    if (!reason)
        lighting->skinned->Trace(*f.skin, frame, f.post, f.sceneWidth, f.sceneHeight, f.ao, f.rt, result);
    else
    {
        if (f.post.rtao_.enabled) result.aoFallback = reason;
        if (f.post.shadowMode_ == SceneShadowMode::RayTraced) result.shadowFallback = reason;
    }
    timings.Begin(f.result.requestId);
    auto* masks = EffectTextures(frame);
    if (!ViewTimings::Measure(frame.effects.empty() ? nullptr : &timings, ViewTimings::VfxEvaluate, [&] {
        return effects.Prepare(frame, *assets, masks, config.effectDirectory, error);
    }))
        return f.Fail("vfx", error);
    if (!sky.Prepare(*assets, frame, result.hdr && UsesSceneLighting() && f.view.FullViewport(), error, &timings))
        return f.Fail("lighting_update_failed", error);
    lighting->environment.SetPhysicalSky(sky.Active() ? &sky : nullptr);
    return true;
}

void SceneRenderer::State::Depth(RenderFrame& f)
{
    const auto& frame = f.scene;
    const auto& camera = frame.camera;
    const bool gpu = dynamic.HasGpuDrivenBatches();
    if (!gpu && frame.terrains.empty()) return;
    auto& error = f.result.depthFallback;
    if (!f.view.FullViewport()) { error = "subviewport"; return; }
    if (!f.result.hdr) { error = "no_hdr_depth"; return; }
    if (!hiZ.IsInitialized()) { error = hiZError.empty() ? "unavailable" : hiZError; return; }
    if (gpu && dynamic.GpuDriven().IsFrozenMainActive()) { error = "frozen"; return; }
    const bool occluders = gpu && dynamic.GpuDriven().HasOccluderBatches();
    if (occluders && !dynamic.ExecuteGpuCulling(GpuDrivenScene::CullPassKind::OccluderPrepass,
            camera.viewProj, camera.eye, camera.fovRadians, camera.nearPlane, nullptr, 0, 0, 0, false, error))
        return;
    if (!hiZ.BeginDepthPrepass(f.sceneWidth, f.sceneHeight, error)) return;
    const bool ok = (frame.terrains.empty() || terrain.DrawDepth(frame, error)) &&
        // Static occluders are independent of the indirect occluder batches.
        (!dynamic.IsInitialized() || dynamic.DrawDepthOccluders(frame, error));
    hiZ.EndDepthPrepass();
    f.result.hiZ = ok && hiZ.BuildPyramid(error);
    if (!f.result.hiZ && error.empty()) error = "depth_prepass_failed";
}

bool SceneRenderer::State::Shadows(Scene& scene, RenderFrame& f)
{
    GA_PROFILE_SCOPE_CAT("SceneRenderer::Shadows", ProfileCategory::Shadow);
    const auto& frame = f.scene;
    if (f.result.rtShadow && f.post.csm_.enabled) f.cascadeFallback = "rt_shadow_active";
    if (f.post.shadowMode_ == SceneShadowMode::Off) return true;
    const bool directional = !f.result.rtShadow && frame.primaryLightCastsShadow &&
        frame.primaryLight.type == LightType::Directional && f.cascadeFallback != "invalid_shadow_frustum";
    const bool local = f.localShadows && f.result.hdr;
    if (!directional && !local) return true;
    if (!caster)
    {
        f.result.shadowFallback = "missing_shadow_shader";
        if (f.post.csm_.enabled) f.cascadeFallback = f.result.shadowFallback;
        return !config.requireHdr || f.Fail("shadow", f.result.shadowFallback);
    }
    const bool hasTerrain = !frame.terrains.empty();
    const bool gpu = dynamic.HasGpuDrivenBatches() && dynamic.GpuDriven().HasShadowBatches();
    std::vector<ShadowCasterDraw> casters;
    AABB external;
    if (f.skin)
    {
        const auto& p = f.skin->shadowFocus;
        const Vector3f center(p.x, p.y, hasTerrain ? p.z : 0.0f);
        const float r = frame.shadowBoundsRadius;
        const float below = hasTerrain ? (std::max)(8.0f, r) : 0.5f;
        const float above = hasTerrain ? (std::max)(12.0f, r) : 4.5f;
        external = AABB(center - Vector3f(r, r, below), center + Vector3f(r, r, above));
        if (f.actor.castsShadow)
        {
            casters = f.skin->model.BuildShadowCasters(f.skin->world);
            for (auto& c : casters) c.shadowMask = f.skinModel->shadowMask_;
        }
    }
    if (f.source)
    {
        if (SceneSpatialIndex::IsValidBounds(f.external.worldBounds)) external.Merge(f.external.worldBounds);
        for (auto c : f.source->casters)
        {
            if (!SceneSpatialIndex::IsValidBounds(c.worldBounds)) c.worldBounds = f.external.worldBounds;
            casters.push_back(c);
        }
    }
    const auto bounds = frame.DirectionalShadowBounds(external);
    if (dynamic.IsInitialized())
    {
        if (!f.cascadeFit.count && !local)
            f.cascadeOnly = ExtractShadowOnlyModels(scene, bounds, frame);
        const auto more = dynamic.CollectShadowCasters(frame, &f.cascadeOnly);
        casters.insert(casters.end(), more.begin(), more.end());
    }
    if (casters.empty() && !hasTerrain && !gpu)
    {
        if (f.cascadeFit.count) f.cascadeFallback = "no_casters";
        return true;
    }

    std::string error, passError;
    for (auto& item : casters)
    {
        if (item.cutoff <= 0 || item.cutout) continue;
        if (!maskedCaster)
        {
            auto shader = assets->Load("directional-shadow-caster-mask", error);
            if (!shader || !maskedCaster.Bind(shader, nullptr, error)) return f.Fail("masked_shadow", error);
        }
        item.cutout = &maskedCaster;
    }
    if (local && !localShadows.Render(f.scene.lighting, f.post.localShadowSize_, casters,
            caster, instancedCaster, error))
        return f.Fail("local_shadows", error);
    if (!directional) return true;
    casters.erase(std::remove_if(casters.begin(), casters.end(), [&](const ShadowCasterDraw& c) {
        return !(c.shadowMask & frame.primaryLight.shadowMask);
    }), casters.end());
    if (casters.empty() && !hasTerrain && !gpu) return true;
    const auto& camera = frame.camera;
    const auto before = [&](const Matrix4f& vp) {
        return !gpu || dynamic.ExecuteGpuCulling(GpuDrivenScene::CullPassKind::ShadowPass, vp,
            camera.eye, camera.fovRadians, camera.nearPlane, nullptr, 0, 0, 0, false, error);
    };
    unsigned cascade = 0;
    const auto draw = [&](const Matrix4f& vp) {
        const auto index = cascade++;
        const auto texel = f.cascadeFit.count ? f.cascadeFit.levels[index].texelWorldSize : 0.0f;
        return (!hasTerrain || terrain.DrawShadow(frame, vp, error, index, texel)) &&
            (!gpu || dynamic.DrawGpuShadowCasters(vp, error));
    };
    if (f.cascadeFit.count)
    {
        f.shadow = shadows->Render(caster, bounds, frame.primaryLight.directionToLight,
            casters.data(), casters.size(), passError, true, instancedCaster, draw, before, &f.cascadeFit);
        if (!f.shadow)
        {
            f.cascadeFallback = error.empty() ? passError : error;
            if (f.cascadeFallback.empty()) f.cascadeFallback = "cascade_render_failed";
            f.cascadeFit.count = 0;
            error.clear();
            cascade = 0;
        }
    }
    if (!f.shadow)
        f.shadow = shadows->Render(caster, bounds, frame.primaryLight.directionToLight,
            casters.data(), casters.size(), passError, frame.shadowTexelSnapping, instancedCaster, draw, before);
    if (!f.shadow)
    {
        if (!f.post.csm_.enabled) return f.Fail("shadow", error.empty() ? passError : error);
        f.result.shadowFallback = error.empty() ? passError : error;
        if (f.result.shadowFallback.empty()) f.result.shadowFallback = "no_shadow_map";
        return true;
    }
    f.shadow.normalBias = frame.shadowNormalBias;
    f.shadow.depthBias = frame.shadowDepthBias;
    f.result.shadowMap = true;
    return true;
}

bool SceneRenderer::State::Cull(RenderFrame& f)
{
    // The shadow pass consumes the same indirect arguments. Always rebuild
    // main visibility afterwards, even if creation of optional depth failed.
    if (!dynamic.HasGpuDrivenBatches()) return true;
    auto& camera = f.scene.camera;
    const bool depth = f.result.hiZ;
    std::string error;
    f.result.gpuCulling = dynamic.ExecuteGpuCulling(GpuDrivenScene::CullPassKind::MainView,
        camera.viewProj, camera.eye, camera.fovRadians, camera.nearPlane,
        depth ? hiZ.PyramidTexture() : nullptr, depth ? hiZ.HiZWidth() : 0,
        depth ? hiZ.HiZHeight() : 0, depth ? hiZ.MipCount() : 0, depth, error,
        depth ? hiZ.DepthWidth() : 0, depth ? hiZ.DepthHeight() : 0);
    return f.result.gpuCulling || f.Fail("main_culling", error);
}

bool SceneRenderer::State::Submit(RenderFrame& f, const SceneDrawSource::Draw& draw)
{
    if (!draw) return true;
    const auto before = f.counters.draws;
    std::string error;
    if (!draw({f.scene, lighting->environment, f.shadow, error}))
        return f.Fail("external", error);
    f.external.draws += f.counters.draws - before;
    return true;
}

void SceneRenderer::State::SelectReflections(Scene& scene, RenderFrame& f)
{
    const auto& r = f.post.reflections_;
    if ((!r.planar && !r.ssr) || !f.view.FullViewport() || !lighting->hdr ||
        f.viz != RenderVisualizationMode::Lit || f.view.hdr == HdrPolicy::Disabled) return;
    bool planar = false;
    for (const auto& d : f.scene.dynamicModels)
        if (!d.instances && d.model->planarReceiver_ && r.planar) planar = true;
    ExtractedCamera camera;
    if (planar && !MakeReflectionCamera(f.scene.camera, r.planeHeight, camera))
    {
        f.reflectionFallback = "plane_out_of_view";
        planar = false;
    }
#if !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
    if (!UseMobileReflections() && r.ssr)
        for (const auto& d : f.scene.dynamicModels)
            if (!d.instances && d.model->ssrReceiver_ && !(planar && d.model->planarReceiver_))
                f.ssr = true;
#endif
    if (!planar && !f.ssr) return;
    std::string error;
    if (!dynamic.PrepareReflections(*assets, error))
    {
        f.reflectionFallback = error;
        f.ssr = false;
        return;
    }
    if (!planar) return;
    f.mirror = std::make_unique<ExtractedRenderScene>(ExtractRenderScene(
        static_cast<const Scene&>(scene), float(f.view.width) / f.view.height, {true, nullptr, &camera}));
    auto& models = f.mirror->dynamicModels;
    models.erase(std::remove_if(models.begin(), models.end(), [](const ExtractedModelDraw& d) {
        return d.instances || d.model->planarReceiver_ || !d.model->reflectionVisible_;
    }), models.end());
    ResolveViewLights(scene, *f.mirror, f.post, UsesSceneLighting());
}

bool SceneRenderer::State::FilterMobileMirror(unsigned width, unsigned height)
{
    auto& device = *GRenderDevice;
    if (!device.GetCapabilities().compute) return false;
    if (!mirrorFilter)
    {
        std::string error;
        const auto asset = assets->Load("planar-prefilter", error);
        if (!asset || asset->compute.bytecode.empty()) return false;
        const auto& code = asset->compute.bytecode;
        mirrorFilter = device.CreateShaderStage(ShaderStage::Compute, asset->id, code.data(), code.size());
        if (!mirrorFilter) return false;
    }
    if (!coarseMirror || coarseMirror->GetDesc().nWidth != width || coarseMirror->GetDesc().nHeight != height)
    {
        Texture::Desc desc{};
        desc.nWidth = width;
        desc.nHeight = height;
        desc.nDepth = desc.nMipLevels = 1;
        desc.nFormat = Surface::FMT_A16B16G16R16F;
        coarseMirror = device.CreateComputeTexture(desc);
        if (!coarseMirror) return false;
    }
    const ComputeTextureBinding source{0, {mirrorColor.get()}};
    const ComputeRWTextureBinding dest{0, coarseMirror.get()};
    const ComputeSamplerBinding sampler{0, {TextureFilter::Linear, TextureAddress::Clamp,
        TextureAddress::Clamp, TextureAddress::Clamp, 1}};
    ComputeDispatchDesc desc{};
    desc.shader = mirrorFilter.get();
    desc.srvTextures = &source;
    desc.uavTextures = &dest;
    desc.samplers = &sampler;
    desc.srvTextureCount = desc.uavTextureCount = desc.samplerCount = 1;
    desc.groupCountX = (width + 7) / 8;
    desc.groupCountY = (height + 7) / 8;
    desc.groupCountZ = 1;
    desc.recordInFrame = desc.allowBetweenPasses = true;
    desc.debugName = "PlanarPrefilter";
    return device.DispatchCompute(desc);
}

bool SceneRenderer::State::DrawMirror(RenderFrame& f)
{
    if (!f.mirror || !f.result.hdr) return true;
    GA_PROFILE_SCOPE_CAT("SceneRenderer::PlanarReflection", ProfileCategory::Render);
    auto& device = *GRenderDevice;
    auto& mirror = *f.mirror;
    const auto& r = f.post.reflections_;
    const float scale = UseMobileReflections() ? std::clamp(r.mobileScale, .125f, .5f)
                                               : std::clamp(r.scale, .125f, 1.f);
    const unsigned w = (std::max)(1u, unsigned(f.sceneWidth * scale + .5f));
    const unsigned h = (std::max)(1u, unsigned(f.sceneHeight * scale + .5f));
    if (!mirrorColor || !mirrorDepth || mirrorColor->GetDesc().nWidth != w || mirrorColor->GetDesc().nHeight != h)
    {
        mirrorColor = device.CreateColorTarget(w, h, Surface::FMT_A16B16G16R16F);
        mirrorDepth = device.CreateDepthTarget(w, h, Surface::FMT_D32F);
        if (!mirrorColor || !mirrorDepth)
        {
            f.reflectionFallback = "mirror_targets_unavailable";
            return true;
        }
    }
    mirrorClusters.Build(*assets, mirror, w, h, true, false);
    std::string error;
    const auto before = f.counters.draws;
    {
        RenderPassDesc pass{};
        pass.colorTarget = mirrorColor.get();
        pass.depthTarget = mirrorDepth.get();
        pass.viewportWidth = w;
        pass.viewportHeight = h;
        pass.clearColor = pass.clearDepth = pass.resetBlendState = true;
        pass.clearColorValue = Color(0,0,0,0);
        pass.debugName = "PlanarReflection";
        ScopedRenderPass capture(device,pass);
        if (!capture) return f.Fail("mirror", "Could not begin reflection capture.");
        device.SetRasterizerState({true, CullMode::Back, FillMode::Solid});
        device.SetDepthStencilState({true,true,CompareFunc::Less});
        if (f.visible && f.skinModel->reflectionVisible_ &&
            !lighting->skinned->Draw(*f.skin, *f.skinModel, mirror,
                f.actor.receivesShadow ? f.shadow : DirectionalShadowFrame{}, {}, {}, f.viz, error))
            return f.Fail("mirror_skin", error);
        device.SetRasterizerState({true, CullMode::Back, FillMode::Solid});
        const auto fog = mirror.environment ? mirror.environment->fog_ : FogSettings{};
        if (!dynamic.DrawOpaque(mirror, lighting->environment, &f.shadow, &fog, f.viz, error, nullptr, true))
            return f.Fail("mirror_objects", error);
    }
    f.mirrorDraws = f.counters.draws - before;
    auto& p = f.planar;
    p.color = mirrorColor.get();
    p.depth = mirrorDepth.get();
    p.trace = Vector4f(float(w),float(h),0,0);
#if !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
    if (!UseMobileReflections())
    {
        if (mirrorPyramid.Prepare(*assets, mirrorColor.get(), mirrorDepth.get(), error))
        {
            p.color = mirrorPyramid.Color();
            p.depth = mirrorPyramid.Depth();
        }
        else f.reflectionFallback = error;
    }
    else
#endif
    {
        // Only the small mirror is reduced. No main-view copy or SSR mips.
        p.coarse = p.color;
        const auto cw = (w + 7) / 8, ch = (h + 7) / 8;
        if (r.filterStrength > 0 && FilterMobileMirror(cw, ch))
        {
            p.coarse = coarseMirror.get();
            p.trace.z = float(cw);
            p.trace.w = float(ch);
        }
        else
        {
            if (r.filterStrength > 0) f.reflectionFallback = "mobile_prefilter_unavailable";
            p.trace.z = float(w);
            p.trace.w = float(h);
        }
    }
    p.planarActive = true;
    p.viewProjection = mirror.camera.viewProj;
    MatrixInverse(p.inverse, p.viewProjection);
    p.params = Vector4f(1, r.planeHeight, r.filterStrength, .5f*h*mirror.camera.proj._22);
    return true;
}

bool SceneRenderer::State::DrawObjects(RenderFrame& f)
{
    auto& device = *GRenderDevice;
    const auto& frame = f.scene;
    const auto& camera = frame.camera;
    const auto& sun = frame.primaryLight;
    const FogSettings fog = frame.environment ? frame.environment->fog_ : FogSettings{};
    const bool externalDepth = f.result.hiZ && !f.result.replayed;
    std::string error;
    if (f.showGround)
    {
        const auto settings = frame.environment ? frame.environment->ground_ : InfiniteGroundSettings{};
        if (!lighting->ground.Draw(settings, camera.viewProj, camera.eye, sun.directionToLight,
                sun.color, sun.intensity, f.shadow, fog, f.ao, f.rt, f.viz, error, &frame))
            return f.Fail("ground", error);
    }
    if (!frame.terrains.empty() && !terrain.DrawOpaque(frame, lighting->environment,
            &f.shadow, &fog, &f.ao, &f.rt, f.viz, error, externalDepth))
        return f.Fail("terrain_draw", error);
    if (externalDepth)
        device.SetDepthStencilState({true, true, CompareFunc::LessEqual});

    if (f.visible)
    {
        const auto before = f.counters.draws;
        const auto shadow = f.actor.receivesShadow ? f.shadow : DirectionalShadowFrame{};
        const auto rt = f.actor.receivesShadow ? f.rt : RtShadowFrame{};
        if (!lighting->skinned->Draw(*f.skin, *f.skinModel, frame, shadow, f.ao, rt, f.viz, error))
            return f.Fail("skin_draw", error);
        f.actor.draws += f.counters.draws - before;
    }
    if (f.source && !Submit(f, f.source->beforeDynamic)) return false;
    if (!frame.dynamicModels.empty() || f.result.gpuCulling)
    {
        device.SetBlendState({});
        device.SetDepthStencilState({true, true, externalDepth ? CompareFunc::LessEqual : CompareFunc::Less});
        device.SetRasterizerState({true, CullMode::Back, FillMode::Solid});
        if (!dynamic.DrawOpaque(frame, lighting->environment, &f.shadow, &fog, f.viz, error,
                f.planar.planarActive ? &f.planar : nullptr))
            return f.Fail("dynamic_draw", error);
    }
    if (f.source && !Submit(f, f.source->afterDynamic)) return false;
    return f.ssr || DrawTranslucent(f);
}

bool SceneRenderer::State::DrawTranslucent(RenderFrame& f)
{
    const auto& frame = f.scene;
    const auto& camera = frame.camera;
    std::string error;
    if (frame.ocean && !ocean.Draw(frame, lighting->environment, clouds.Map(), error))
        return f.Fail("ocean_draw", error);
    if (f.source && !Submit(f, f.source->transparent)) return false;
    ParticleAtmosphere air;
    if (sky.Active() && (frame.particles || !frame.effects.empty()))
    {
        const float tx = 1.0f / camera.proj._11;
        const float ty = 1.0f / camera.proj._22;
        air.aerial = sky.Aerial();
        air.view = {1.0f/f.sceneWidth, 1.0f/f.sceneHeight, tx, ty};
        air.inverseFar = 1.0f / AtmosphereLayout::FarCorner(camera.farPlane,tx,ty);
        air.slices = float(sky.Layout().slices);
    }
    if (f.viz == RenderVisualizationMode::Lit && !particles.Draw(error,air))
        return f.Fail("particles_draw", error);
    if (f.viz == RenderVisualizationMode::Lit && !frame.effects.empty() &&
        !ViewTimings::Measure(&timings, ViewTimings::VfxDraw, [&] { return effects.Draw(error, air); }))
        return f.Fail("vfx_draw", error);
    return true;
}

bool SceneRenderer::State::Compose(RenderFrame& f)
{
    auto& device = *GRenderDevice;
    const auto& v = f.view;
    auto& result = f.result;
    const auto defaults = [&] {
        device.SetViewport(v.viewport.x, v.viewport.y, v.viewport.width, v.viewport.height);
        device.SetBlendState({});
        device.SetDepthStencilState({true, true, CompareFunc::Less});
        device.SetRasterizerState({true, CullMode::Back, FillMode::Solid});
    };
    defaults();
    if (v.clearOutput)
        device.Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER, v.clearColor);
    const auto draw = [&] {
        defaults();
        bool ok = true;
        const auto objects = [&] {
            ok = DrawObjects(f);
            defaults();
        };
        if (result.hdr)
        {
            std::string error;
            const auto* sky = f.showSky ? &f.scene.camera.clipToSky : nullptr;
            // An unsuccessful FXAA output may already have written the external
            // depth. Replay against the cleared active depth, without re-culling.
            auto* depth = result.hiZ && !result.replayed ? hiZ.DepthTarget() : nullptr;
            auto bloom = f.post.bloom_;
            if (f.scene.ocean && ocean.SkipBloom()) bloom.enabled = false;
            HdrOpaqueExtension extension;
#if !defined(GA_PLATFORM_ANDROID) && !defined(GA_PLATFORM_OHOS)
            bool ready = false;
            if (f.ssr)
            {
                extension.prepare = [&](RenderTarget* color, RenderTarget* z, std::string&) {
                    timings.Switch(ViewTimings::Ssr);
                    std::string reason;
                    ready = ok && screenPyramid.Prepare(*assets, color, z, reason);
                    if (!ready) f.reflectionFallback = reason;
                    return true; // Keep the original IBL and draw transparency on failure.
                };
                extension.draw = [&](std::string& detail) {
                    if (ready)
                    {
                        const auto& camera = f.scene.camera;
                        const auto& r = f.post.reflections_;
                        ReflectionView p;
                        p.planarActive = f.planar.planarActive;
                        p.color = screenPyramid.Color();
                        p.depth = screenPyramid.Depth();
                        p.viewProjection = camera.viewProj;
                        MatrixInverse(p.inverse,p.viewProjection);
                        p.params = Vector4f(2,0,r.filterStrength,.5f*f.sceneHeight*camera.proj._22);
                        p.trace = Vector4f(float(f.sceneWidth),float(f.sceneHeight),r.ssrDistance,r.ssrThickness);
                        const auto fog = f.scene.environment ? f.scene.environment->fog_ : FogSettings{};
                        device.SetDepthStencilState({true,false,CompareFunc::Equal});
                        device.SetRasterizerState({true,CullMode::Back,FillMode::Solid});
                        if (!dynamic.DrawOpaque(f.scene, lighting->environment, &f.shadow, &fog, f.viz, detail, &p))
                            return false;
                        f.ssrApplied = true;
                        device.SetDepthStencilState({true,true,CompareFunc::Less});
                    }
                    timings.Switch(ViewTimings::Other);
                    if (ok) ok = DrawTranslucent(f);
                    defaults();
                    return ok;
                };
            }
#endif
            HdrScene::Composite composite;
            if (v.linearPass)
                composite = [&](RenderTarget& color, RenderTarget& z, std::string& message) {
                    return ok && v.linearPass(color, z, f.scene.camera, timings, message);
                };
            if (!lighting->hdr.Draw(v.width, v.height, sky, f.post.exposureEv_, bloom,
                    f.viz, objects, error, depth, &this->sky, f.image, f.scene.camera.proj,
                    f.ssr ? &extension : nullptr, composite,
                    f.viz == RenderVisualizationMode::Lit && !f.scene.effects.empty()))
                return ok ? f.Fail("hdr_draw", error) : false;
        }
        else
            objects();
        return ok && (!f.source || Submit(f, f.source->display));
    };
    FrameComposer::Resolve resolve;
    if (f.post.fxaaEnabled_ && f.viz == RenderVisualizationMode::Lit)
    {
        if (post)
        {
            resolve = [&](const std::function<void()>& submit) {
                return post.TryDrawFxaa(v.width, v.height, v.viewport, v.clearColor, submit, result.fxaaFallback);
            };
        }
        else result.fxaaFallback = fxaaError.empty() ? "missing_fxaa_shader" : fxaaError;
    }
    const auto output = FrameComposer::Compose(f.scene, f.counters, draw, resolve, [&] {
        result.replayed = true;
        f.actor.draws = f.external.draws = 0;
    });
    result.fxaa = output.fxaa;
    defaults();
    if (!output.drawn) return false;
    const bool ok = !f.source || Submit(f, f.source->overlay);
    defaults();
    return ok;
}

void SceneRenderer::State::Publish(RenderFrame& f)
{
    GA_PROFILE_SCOPE_CAT("SceneRenderer::Publish", ProfileCategory::Render);
    SceneFrameInfo info;
    const auto& result = f.result;
    const auto& rect = f.view.viewport;
    info.left = static_cast<int>(rect.x);
    info.top = static_cast<int>(rect.y);
    info.width = static_cast<int>(rect.width);
    info.height = static_cast<int>(rect.height);
    info.hdrAvailable = static_cast<bool>(lighting->hdr);
    info.hdr = result.hdr;
    info.shadowMap = result.shadowMap;
    info.rtShadow = result.rtShadow;
    info.rtao = result.rtao;
    info.dynamicReceivesShadow = true;
    const auto& lightInfo = f.scene.lighting;
    info.infiniteGroundLightSlots = !f.showGround ? 0u : lightInfo.modern ?
        lightInfo.directionalCount + lightInfo.localCount : 1u;
    info.gpuDriven = dynamic.GpuDriven().GetLastFrameStats();
    info.spatialIndex = f.scene.spatialStats;
    info.surfaceStats = dynamic.SurfaceStats();
    info.particleStats = particles.Stats().ToJson();
    info.effectStats = effects.Stats();
    info.pipeline = {{"request_id", result.requestId}, {"device_generation", generation},
        {"render_profile", IsMobileRender() ? "mobile" : "desktop"},
        {"mobile_reflections", UseMobileReflections()},
        {"viewport", {rect.x, rect.y, rect.width, rect.height}}, {"fxaa", result.fxaa},
        {"replayed", result.replayed}, {"hi_z", result.hiZ}, {"gpu_culling", result.gpuCulling},
        {"hdr", result.hdr}, {"shadow_map", result.shadowMap}, {"rt_shadow", result.rtShadow}, {"rtao", result.rtao},
        {"supported", {{"ray_tracing", GRenderDevice->SupportsRayTracing()}, {"hi_z", hiZ.IsInitialized()},
            {"fxaa", static_cast<bool>(post)}, {"hdr", info.hdrAvailable}}},
        {"requested", {{"fxaa", f.post.fxaaEnabled_}, {"rtao", f.post.rtao_.enabled},
            {"rt_shadow", f.post.shadowMode_ == SceneShadowMode::RayTraced}}},
        {"fallback", {{"depth", result.depthFallback}, {"shadow", result.shadowFallback}, {"rtao", result.aoFallback},
            {"fxaa", result.fxaaFallback}, {"environment", result.environmentFallback}}}};
    if (f.scene.ocean) info.pipeline["ocean"] = ocean.Stats();
    info.pipeline["reflections"] = {{"planar", f.planar.planarActive}, {"ssr", f.ssrApplied},
        {"width", unsigned(f.planar.trace.x)}, {"height", unsigned(f.planar.trace.y)},
        {"draws", f.mirrorDraws}, {"fallback", f.reflectionFallback}};
    auto* imageDepth = f.image.NeedsDepth() ? lighting->hdr.ImageDepth() : nullptr;
    info.pipeline["image"] = {{"render_scale", f.image.renderScale},
        {"resolution", {f.sceneWidth, f.sceneHeight}}, {"depth", imageDepth != nullptr},
        {"aces", result.hdr && f.image.aces && GetHdrDisplayMode(f.viz) == HdrDisplayMode::AcesTonemap},
        {"lift", f.image.lift}, {"gain", f.image.gain},
        {"contrast", f.image.contrast}, {"saturation", f.image.saturation},
        {"vignette", f.image.vignette}, {"vignette_smoothness", f.image.vignetteSmoothness},
        {"near_blur", {f.image.nearBlurStart, f.image.nearBlurEnd}},
        {"far_blur", {f.image.farBlurStart, f.image.farBlurEnd}}, {"blur_radius", f.image.blurRadius}};
    const auto& grid = lightInfo.grid;
    info.pipeline["requested"]["forward_plus"] = lightInfo.requested;
    info.pipeline["supported"]["forward_plus"] = lightInfo.supported;
    info.pipeline["fallback"]["forward_plus"] = lightInfo.fallback;
    info.pipeline["lighting_path"] = lightInfo.active ? "clustered_forward_plus" :
        (lightInfo.modern ? "sun_four" : "legacy_four");
    auto& clusterStats = info.pipeline["forward_plus"];
    clusterStats = {{"requested", lightInfo.requested}, {"active", lightInfo.active},
        {"supported", lightInfo.supported}, {"fallback", lightInfo.fallback},
        {"sun_id", lightInfo.sunId}, {"invalid_sun", lightInfo.invalidSun},
        {"directional_count", lightInfo.directionalCount}, {"directional_capacity", LightRig::MaxLights},
        {"local_capacity", lightInfo.Capacity()}, {"local_count", lightInfo.localCount},
        {"visible_local", lightInfo.visibleLocal}, {"local_shadow_unsupported", lightInfo.localShadows - lightInfo.shadowTiles},
        {"local_shadow_tiles", lightInfo.shadowTiles}, {"local_shadow_size", lightInfo.tileSize},
        {"truncated_local", lightInfo.modern ? lightInfo.visibleLocal - lightInfo.localCount : 0u},
        {"tile_size", grid.tile}, {"grid", {grid.columns, grid.rows, grid.slices}},
        {"max_lights_per_tile", lightInfo.maxLightsPerTile},
        {"pretransformed", lightInfo.pretransformed}, {"reused", lightInfo.reused},
        {"mask_words", grid.words}, {"quality", lightInfo.low ? "low" : "standard"},
        {"table_format", "rgba32f"}, {"max_cluster_lights", nullptr}};
    if (lightInfo.invalidSun)
        for (const auto& item : lightInfo.candidates)
            if (!item.visible && item.light.type == LightType::Directional)
                clusterStats["suppressed_sun_id"] = item.id;
    if (lightInfo.maxClusterLights >= 0) clusterStats["max_cluster_lights"] = lightInfo.maxClusterLights;
    if (lightInfo.active && lightInfo.localCount)
    {
        const std::weak_ptr<std::uint64_t> token = current;
        info.exportTargets["cluster_heatmap"] = [this, token, id = result.requestId](
            std::vector<std::uint8_t>& rgba, uint32& w, uint32& h, float& minimum, float& maximum, std::string& error) {
            const auto active = token.lock();
            if (!active || *active != id || !GRenderDevice || GRenderDevice->GetDeviceGeneration() != generation)
            {
                error = "This cluster mask belongs to an expired render request.";
                return false;
            }
            return clusters.Export(rgba, w, h, minimum, maximum, error);
        };
    }
    const auto& csm = f.shadow.cascades;
    info.pipeline["requested"]["csm"] = f.post.csm_.enabled;
    info.pipeline["supported"]["csm"] = UsesSceneLighting() && caster != nullptr && static_cast<bool>(lighting->hdr);
    info.pipeline["fallback"]["csm"] = f.cascadeFallback;
    auto& diagnostics = info.pipeline["csm"];
    diagnostics = {{"active", csm.count > 0}, {"count", csm.count}, {"tile_size", csm.tileSize},
        {"max_size", ShadowMaxSize()}, {"map_size", f.shadow ? f.shadow.depth->GetDesc().nWidth : 0u},
        {"pcf_samples", f.shadow ? ShadowPcfSamples(csm.count) : 0u},
        {"atlas_size", csm.tileSize * 2}, {"quality", ShadowCascadeQuality()}, {"debug", csm.debugMode},
        {"levels", nlohmann::json::array()}};
    for (unsigned i = 0; i < csm.count; ++i)
    {
        const auto& level = csm.levels[i];
        diagnostics["levels"].push_back({{"index", i}, {"near_m", level.start}, {"far_m", level.end},
            {"blend_start_m", level.blendStart}, {"texel_m", level.texelWorldSize}, {"span_m", level.depthSpan},
            {"cpu_caster_draws", level.submitted}, {"tile", {i % 2, i / 2}}});
        const std::weak_ptr<std::uint64_t> token = current;
        info.exportTargets["csm" + std::to_string(i)] = [this, token, i, id = result.requestId](
            std::vector<std::uint8_t>& rgba, uint32& w, uint32& h, float& minD, float& maxD, std::string& error) {
            const auto active = token.lock();
            if (!active || *active != id || !GRenderDevice || GRenderDevice->GetDeviceGeneration() != generation)
            {
                error = "This cascade belongs to an expired render request.";
                return false;
            }
            return shadows->ExportTile(i, rgba, w, h, minD, maxD, error);
        };
    }
    info.pipeline["atmosphere"] = sky.Stats();
    if (sky.Active() && f.source && f.source->transparent)
        info.pipeline["atmosphere"]["transparent_fallback"] = "external_transparency";
    const bool hasPyramid = result.hiZ && hiZ.IsReady();
    if (hasPyramid || imageDepth)
    {
        const std::weak_ptr<std::uint64_t> token = current;
        info.exportHiZ = [this, token, id = result.requestId, imageDepth, hasPyramid](int mip, std::vector<std::uint8_t>& rgba,
            uint32& w, uint32& h, float& minD, float& maxD, std::string& error) {
            const auto active = token.lock();
            if (!active || *active != id || !GRenderDevice || GRenderDevice->GetDeviceGeneration() != generation)
            {
                error = "This depth target belongs to an expired render request.";
                return false;
            }
            if (imageDepth && mip < 0)
                return HiZPass::ExportDepthRgba8(*imageDepth, rgba, w, h, minD, maxD, error);
            if (!hasPyramid)
            {
                error = "Scene depth is available without a Hi-Z pyramid.";
                return false;
            }
            return hiZ.ExportDepthOrMipRgba8(mip, rgba, w, h, minD, maxD, error);
        };
    }
    info.pipeline["clouds"] = clouds.Stats();
    info.pipeline["gpu_timing"] = timings.result;
    info.pipeline["exact_gpu_stats"] = f.view.exactGpuStats;
    // Only explicit export requests incur a GPU readback. Preserve signed values
    // (e.g. SH) in the range statistics.
    const auto expose = [&](const std::string& name, Texture* texture, bool alpha = false,
        uint32 x = 0, uint32 y = 0, uint32 width = 0, uint32 height = 0) {
        if (!texture) return;
        const std::weak_ptr<std::uint64_t> token = current;
        info.exportTargets[name] = [this, token, id = result.requestId, texture, alpha, x, y, width, height](
            std::vector<std::uint8_t>& rgba, uint32& w, uint32& h, float& lo, float& hi, std::string& error) {
            const auto active = token.lock();
            if (!active || *active != id || !GRenderDevice || generation != GRenderDevice->GetDeviceGeneration())
            {
                error = "Expired lighting target.";
                return false;
            }
            const auto& desc = texture->GetDesc();
            w = width ? width : desc.nWidth;
            h = height ? height : desc.nHeight;
            std::vector<std::uint16_t> pixels(size_t(desc.nWidth) * desc.nHeight * 4);
            if (desc.nFormat != Surface::FMT_A16B16G16R16F || w+x > desc.nWidth || h+y > desc.nHeight ||
                !GRenderDevice->ReadTexture2D(*texture, pixels.data(), pixels.size() * sizeof(std::uint16_t)))
            {
                error = "Cannot read the requested RGBA16F lighting target.";
                return false;
            }
            rgba.resize(size_t(w)*h*4);
            lo = 65504.0f;
            hi = -65504.0f;
            for (uint32 j=0; j<h; ++j)
                for (uint32 i=0; i<w; ++i)
                {
                    const auto dst = (size_t(j)*w+i)*4;
                    const auto src = (size_t(j+y)*desc.nWidth+i+x)*4;
                    for (uint32 k=0; k<3; ++k)
                    {
                        const float v = HalfToFloat(pixels[src + (alpha ? 3 : k)]);
                        if (!std::isfinite(v)) { error = "Non-finite lighting texel."; return false; }
                        lo = (std::min)(lo, v);
                        hi = (std::max)(hi, v);
                        rgba[dst+k] = static_cast<std::uint8_t>(255.0f * std::clamp(v,0.0f,1.0f) + 0.5f);
                    }
                    rgba[dst+3] = 255;
                }
            return true;
        };
    };
    if (sky.Active())
    {
        expose("cloud_rgb", clouds.Map());
        expose("cloud_transmittance", clouds.Map(), true);
        expose("sky_view", sky.SkyView());
        expose("sky_transmittance", sky.Transmittance());
        expose("sky_sh", sky.EnvironmentAtlas(), false, 0, 0, 10, 1);
        const auto& layout = sky.Layout();
        for (uint32 m = 0; m < layout.levels; ++m)
        {
            const auto edge = (layout.edge >> m) + 2;
            expose("sky_mip" + std::to_string(m), sky.EnvironmentAtlas(), false, 0, layout.MipY(m), 6*edge, edge);
        }
        for (uint32 s = 0; s < layout.slices; ++s)
            expose("aerial_transmittance" + std::to_string(s), sky.Aerial(), false,
                (s%8)*layout.TileWidth()+1, layout.AerialHeight()/2+(s/8)*layout.TileHeight()+1,
                layout.TileWidth()-2, layout.TileHeight()-2);
    }
    for (const auto& entry : info.exportTargets)
        info.pipeline["export_targets"].push_back(entry.first);
    const auto memory = dynamic.GetTextureMemoryStats();
    info.textureCount = memory.cachedTextures + memory.trackedExternalTextures;
    info.compressedTextureCount = memory.compressedTextures;
    info.textureVramBytes = memory.totalVramBytes;
    if (terrain.IsInitialized())
    {
        const auto stats = terrain.GetLastFrameStats();
        info.terrainCount = stats.terrainCount;
        info.terrainVisiblePatches = stats.visiblePatches;
        info.terrainTriangles = stats.renderedTriangles;
        info.terrainVramBytes = stats.vramBytes;
        info.terrainUncompressedEquivalentBytes = stats.uncompressedEquivalentBytes;
        info.terrainBuildState = stats.buildState;
        info.terrainBuildProgress = stats.buildProgress;
        info.textureVramBytes += stats.vramBytes;
    }
    const auto add = [&](ExternalNodeRenderState& node) {
        const bool shadow = result.shadowMap || result.rtShadow;
        node.castsShadow &= shadow;
        node.receivesShadow &= shadow;
        info.externalNodes.push_back(node);
    };
    if (f.skin && f.actor.nodeId != InvalidNodeId)
    {
        f.skin->model.AccumulateTextureStats(info.textureCount, info.compressedTextureCount, info.textureVramBytes);
        std::vector<Vector3f> corners;
        f.skin->model.RestBounds().GetVertexPos(corners);
        for (const auto& p : corners) f.actor.worldBounds.Merge(p * f.skin->world);
        add(f.actor);
    }
    if (f.source && f.external.nodeId != InvalidNodeId) add(f.external);
    f.view.observer->Publish(f.scene, info, f.counters);
}

FrameResult SceneRenderer::Render(Scene& scene, const SceneViewRequest& view,
    const SceneSkin* skin, const SceneDrawSource* source)
{
    GA_PROFILE_SCOPE_CAT("SceneRenderer::Render", ProfileCategory::Render);
    auto& state = *state_;
    FrameResult output;
    *state.current = output.requestId = ++nextRequestId_;
    output.stage = "viewport";
    if (!view.width || !view.height || !view.viewport.width || !view.viewport.height)
    {
        output.status = FrameStatus::Skipped;
        return output;
    }
    if (!FrameComposer::ValidViewport(view.width, view.height, view.viewport))
    {
        output.error = "View rectangle exceeds the output.";
        return output;
    }
    output.stage = "device";
    if (!GRenderDevice || !state.assets || GRenderDevice->GetDeviceGeneration() != state.generation)
    {
        output.error = "Initialize the renderer for the active device generation.";
        return output;
    }
    auto extracted = ExtractRenderScene(scene, float(view.viewport.width) / float(view.viewport.height),
        {true, view.fallbackCamera});
    if (!extracted.hasCamera)
    {
        output.stage = "camera";
        output.error = "No active camera or fallback camera.";
        return output;
    }
    if (view.postOverride) extracted.postProcess = view.postOverride;
    const PostProcessComponent defaults;
    const auto& post = extracted.postProcess ? *extracted.postProcess : defaults;
    RenderFrame frame(view, std::move(extracted), post, skin, source, output);
    const bool supportsDirect = state.UsesSceneLighting() ||
        (post.forwardPlus_.enabled && state.config.customEnvironmentForwardPlus);
    ResolveViewLights(scene, frame.scene, post, supportsDirect &&
        view.FullViewport() && view.hdr != HdrPolicy::Disabled);
    output.stage = "skin";
    if (skin && !PrepareSkin(skin->model, output.error)) return output;
    if (source && !source->node.ready && !source->casters.empty())
    {
        output.error = "An unavailable external model cannot cast shadows.";
        return output;
    }
    if (source && source->node.nodeId != InvalidNodeId)
    {
        const auto* node = scene.FindById(source->node.nodeId);
        const auto* model = node ? node->GetComponent<ModelComponent>() : nullptr;
        if ((skin && source->node.nodeId == skin->node) ||
            (model && model->source_ != ModelSource::External && model->source_ != ModelSource::GltfSkinned))
        {
            output.stage = "external";
            output.error = "A model cannot be submitted by two render paths.";
            return output;
        }
    }
    struct EndTimingOnFailure
    {
        ViewTimings& timing;
        ~EndTimingOnFailure() { timing.End(false); }
    } guard{state.timings};
    if (!state.Prepare(scene, frame)) return output;
    state.clouds.Prepare(*state.assets, frame.scene, state.sky, &state.timings);
    if (frame.scene.ocean)
    {
        std::string error;
        const double t = view.oceanTime >= 0 ? view.oceanTime : SimulationControl::Get().TotalSimTime();
        if (!ViewTimings::Measure(&state.timings, ViewTimings::OceanSimulation, [&] {
            return state.ocean.Prepare(*state.assets, frame.scene, state.config.oceanDetail, t, error);
        }))
        {
            frame.Fail("ocean_prepare", error);
            return output;
        }
    }
    else state.ocean.Reset();
    state.Depth(frame);
    if (!ViewTimings::Measure(&state.timings, ViewTimings::Shadows, [&] { return state.Shadows(scene, frame); }) ||
        (frame.mirror && !ViewTimings::Measure(&state.timings, ViewTimings::Planar, [&] { return state.DrawMirror(frame); })) ||
        !state.Cull(frame))
        return output;
    state.timings.Switch(ViewTimings::Clusters);
    state.clusters.Build(*state.assets, frame.scene, frame.sceneWidth, frame.sceneHeight, output.hdr, view.exactGpuStats);
    output.shadowMap |= frame.scene.lighting.shadowTiles != 0;
    state.timings.Switch(ViewTimings::Other);
    if (view.prepareLighting)
    {
        std::string error;
        if (!view.prepareLighting(frame.scene.lighting, frame.scene.camera, frame.sceneHeight, state.timings, error))
        {
            frame.Fail("prepare_lighting", error);
            return output;
        }
        state.timings.Switch(ViewTimings::Other);
    }
    if (!state.Compose(frame))
        return output;
    state.timings.End(true);
    if (output.gpuCulling)
        state.dynamic.UpdateGpuStatsReadback(view.exactGpuStats);
    output.status = FrameStatus::Rendered;
    output.stage = "complete";
    if (view.observer) state.Publish(frame);
    return output;
}
} // namespace Aurora
