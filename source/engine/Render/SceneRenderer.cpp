#include "Core/stdheader.h"
#include "Render/SceneRenderer.h"

#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Render/FrameComposer.h"
#include "Render/HdrScene.h"
#include "Render/HiZPass.h"
#include "Render/SceneDynamicRenderer.h"
#include "Render/SceneParticlePass.h"
#include "Render/SceneSkinnedPass.h"
#include "Render/TerrainRenderer.h"

#include <algorithm>
#include <limits>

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
    ExternalNodeRenderState actor, external;
    DirectionalShadowFrame shadow;
    RtaoFrame ao;
    RtShadowFrame rt;
    bool visible = false, showGround = false, showSky = false;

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
        return environment.CreateFromHdr(std::filesystem::u8path(component.hdrPath_), error);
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
    std::unique_ptr<SceneLighting> lighting;
    std::unique_ptr<DirectionalShadowPass> shadows;
    std::shared_ptr<const ShaderAsset> caster, instancedCaster;
    ShadowDepthProgram maskedCaster;
    SceneDynamicRenderer dynamic;
    TerrainRenderer terrain;
    SceneParticlePass particles;
    HiZPass hiZ;
    PostProcess post;
    std::string fxaaError, hiZError;

    ~State()
    {
        current.reset();
        particles.Reset();
        terrain.Reset();
        hiZ.Reset();
        dynamic.Reset();
    }

    bool Rebuild(const ExtractedRenderScene& scene, SkinnedModel* model, std::string& error);
    bool Prepare(Scene& scene, RenderFrame& frame);
    void Depth(RenderFrame& frame);
    bool Shadows(Scene& scene, RenderFrame& frame);
    bool Cull(RenderFrame& frame);
    bool DrawObjects(RenderFrame& frame);
    bool Submit(RenderFrame& frame, const SceneDrawSource::Draw& draw);
    bool Compose(RenderFrame& frame);
    void Publish(RenderFrame& frame);
};

SceneRenderer::SceneRenderer() : state_(std::make_unique<State>()) {}
SceneRenderer::~SceneRenderer() = default;
void SceneRenderer::Reset() { state_ = std::make_unique<State>(); }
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
    if (config.terrain && !next->terrain.Initialize(assets, error)) return false;
    if (config.hiZ) next->hiZ.Initialize(assets, next->hiZError);
    if (assets.Contains(PostProcess::FxaaShaderId)) next->post.Create(assets, next->fxaaError);
    state_.swap(next);
    return true;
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
    if (dynamic.IsInitialized() && !dynamic.Prepare(frame, error))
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
    f.showGround = lighting->ground && frame.terrains.empty() &&
        (!frame.environment || frame.environment->infiniteGroundEnabled_);
    const bool linear = f.showSky || f.showGround || f.visible || frame.particles ||
        !frame.terrains.empty() || !frame.dynamicModels.empty() || dynamic.HasGpuDrivenBatches() ||
        (f.source && (f.source->beforeDynamic || f.source->afterDynamic || f.source->transparent));
    result.hdr = lighting->hdr && (f.view.hdr == HdrPolicy::Required ||
        (linear && f.view.hdr == HdrPolicy::Automatic));
    if (f.view.hdr == HdrPolicy::Required && !result.hdr)
        return f.Fail("hdr", "HDR resources are missing.");

    // The two-instance TLAS currently represents a skinned subject and a flat
    // receiver only. Never use its depth or shadows for a terrain or subview.
    const char* reason = !frame.terrains.empty() ? "terrain" : !f.view.FullViewport() ? "subviewport" :
        !f.visible ? "no_subject" : !f.showGround ? "no_ground" :
        !f.actor.castsShadow ? "subject_shadow_disabled" : nullptr;
    if (!reason)
        lighting->skinned->Trace(*f.skin, frame, f.post, f.view.width, f.view.height, f.ao, f.rt, result);
    else
    {
        if (f.post.rtao_.enabled) result.aoFallback = reason;
        if (f.post.shadowMode_ == SceneShadowMode::RayTraced) result.shadowFallback = reason;
    }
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
    if (!hiZ.BeginDepthPrepass(f.view.width, f.view.height, error)) return;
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
    if (f.post.shadowMode_ == SceneShadowMode::Off || f.result.rtShadow || !frame.primaryLightCastsShadow)
        return true;
    if (!caster)
    {
        f.result.shadowFallback = "missing_shadow_shader";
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
            casters = f.skin->model.BuildShadowCasters(f.skin->world);
    }
    if (f.source)
    {
        if (SceneSpatialIndex::IsValidBounds(f.external.worldBounds)) external.Merge(f.external.worldBounds);
        casters.insert(casters.end(), f.source->casters.begin(), f.source->casters.end());
    }
    const auto bounds = frame.DirectionalShadowBounds(external);
    if (dynamic.IsInitialized())
    {
        const auto outside = ExtractShadowOnlyModels(scene, bounds, frame);
        const auto more = dynamic.CollectShadowCasters(frame, &outside);
        casters.insert(casters.end(), more.begin(), more.end());
    }
    if (casters.empty() && !hasTerrain && !gpu) return true;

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
    const auto& camera = frame.camera;
    const auto before = [&](const Matrix4f& vp) {
        return !gpu || dynamic.ExecuteGpuCulling(GpuDrivenScene::CullPassKind::ShadowPass, vp,
            camera.eye, camera.fovRadians, camera.nearPlane, nullptr, 0, 0, 0, false, error);
    };
    const auto draw = [&](const Matrix4f& vp) {
        return (!hasTerrain || terrain.DrawShadow(frame, vp, error)) &&
            (!gpu || dynamic.DrawGpuShadowCasters(vp, error));
    };
    f.shadow = shadows->Render(caster, bounds, frame.primaryLight.directionToLight,
        casters.data(), casters.size(), passError, frame.shadowTexelSnapping, instancedCaster, draw, before);
    if (!f.shadow) return f.Fail("shadow", error.empty() ? passError : error);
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
                sun.color, sun.intensity, f.shadow, fog, f.ao, f.rt, f.viz, error))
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
        if (!lighting->skinned->Draw(*f.skin, frame, shadow, f.ao, rt, f.viz, error))
            return f.Fail("skin_draw", error);
        f.actor.draws += f.counters.draws - before;
    }
    if (f.source && !Submit(f, f.source->beforeDynamic)) return false;
    if (!frame.dynamicModels.empty() || f.result.gpuCulling)
    {
        device.SetBlendState({});
        device.SetDepthStencilState({true, true, externalDepth ? CompareFunc::LessEqual : CompareFunc::Less});
        device.SetRasterizerState({true, CullMode::Back, FillMode::Solid});
        if (!dynamic.DrawOpaque(frame, lighting->environment, &f.shadow, &fog, f.viz, error))
            return f.Fail("dynamic_draw", error);
    }
    if (f.source && (!Submit(f, f.source->afterDynamic) || !Submit(f, f.source->transparent))) return false;
    if (f.viz == RenderVisualizationMode::Lit && !particles.Draw(error))
        return f.Fail("particles_draw", error);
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
            if (!lighting->hdr.Draw(v.width, v.height, sky, f.post.exposureEv_, f.post.bloom_,
                    f.viz, objects, error, depth))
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
    info.infiniteGroundLightSlots = f.showGround ? 1 : 0;
    info.gpuDriven = dynamic.GpuDriven().GetLastFrameStats();
    info.spatialIndex = f.scene.spatialStats;
    info.surfaceStats = dynamic.SurfaceStats();
    info.particleStats = particles.Stats().ToJson();
    info.pipeline = {{"request_id", result.requestId}, {"device_generation", generation},
        {"viewport", {rect.x, rect.y, rect.width, rect.height}}, {"fxaa", result.fxaa},
        {"replayed", result.replayed}, {"hi_z", result.hiZ}, {"gpu_culling", result.gpuCulling},
        {"hdr", result.hdr}, {"shadow_map", result.shadowMap}, {"rt_shadow", result.rtShadow}, {"rtao", result.rtao},
        {"supported", {{"ray_tracing", GRenderDevice->SupportsRayTracing()}, {"hi_z", hiZ.IsInitialized()},
            {"fxaa", static_cast<bool>(post)}, {"hdr", info.hdrAvailable}}},
        {"requested", {{"fxaa", f.post.fxaaEnabled_}, {"rtao", f.post.rtao_.enabled},
            {"rt_shadow", f.post.shadowMode_ == SceneShadowMode::RayTraced}}},
        {"fallback", {{"depth", result.depthFallback}, {"shadow", result.shadowFallback}, {"rtao", result.aoFallback},
            {"fxaa", result.fxaaFallback}, {"environment", result.environmentFallback}}}};
    if (result.hiZ && hiZ.IsReady())
    {
        const std::weak_ptr<std::uint64_t> token = current;
        info.exportHiZ = [this, token, id = result.requestId](int mip, std::vector<std::uint8_t>& rgba,
            uint32& w, uint32& h, float& minD, float& maxD, std::string& error) {
            const auto active = token.lock();
            if (!active || *active != id || !GRenderDevice || GRenderDevice->GetDeviceGeneration() != generation)
            {
                error = "This depth target belongs to an expired render request.";
                return false;
            }
            return hiZ.ExportDepthOrMipRgba8(mip, rgba, w, h, minD, maxD, error);
        };
    }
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
    if (!state.Prepare(scene, frame)) return output;
    state.Depth(frame);
    if (!state.Shadows(scene, frame) || !state.Cull(frame) || !state.Compose(frame))
        return output;
    if (output.gpuCulling)
        state.dynamic.UpdateGpuStatsReadback(view.exactGpuStats);
    output.status = FrameStatus::Rendered;
    output.stage = "complete";
    if (view.observer) state.Publish(frame);
    return output;
}
} // namespace Aurora
