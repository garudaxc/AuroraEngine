#include "Render/Pipeline/SceneRenderExtractor.h"

#include <algorithm>
#include <unordered_set>

namespace Aurora
{
namespace
{

const LODGroupComponent* ModelLodGroup(const SceneNode& node)
{
    const auto* owner = node.IsPrefabDerived() && node.Parent() ? node.Parent() : &node;
    const auto* group = owner->GetComponent<LODGroupComponent>();
    return group && group->IsEnabled() ? group : nullptr;
}

template <typename ScenePtr, typename NodeRef>
void AppendModelDraw(ExtractedRenderScene& out, NodeRef& node)
{
    auto* model = node.template GetComponent<ModelComponent>();
    if (!model || !model->IsEnabled() || !model->visible_)
        return;

    ExtractedModelDraw draw;
    draw.nodeId = node.Id();
    draw.node = &node;
    draw.model = model;
    if constexpr (!std::is_const_v<std::remove_pointer_t<ScenePtr>>)
        draw.mutableModel = model;
    auto* inst = node.template GetComponent<InstanceComponent>();
    if (inst && inst->IsEnabled())
    {
        draw.instances = inst;
        if constexpr (!std::is_const_v<std::remove_pointer_t<ScenePtr>>)
            draw.mutableInstances = inst;
        inst->EnsureGenerated(model->LocalBounds());
        draw.instanceCount = inst->InstanceCount();
    }
    draw.lodGroup = ModelLodGroup(node);
    draw.world = node.WorldMatrix();
    draw.normalTransform = node.WorldNormalMatrix();
    draw.worldBounds = node.WorldBounds(false);
    out.sceneBounds.Merge(draw.worldBounds);

    if (model->source_ == ModelSource::Primitive || model->source_ == ModelSource::GltfStatic ||
        model->source_ == ModelSource::Procedural || model->source_ == ModelSource::CatalogAsset)
        out.dynamicModels.push_back(draw);
    else if (model->source_ == ModelSource::External || model->source_ == ModelSource::GltfSkinned)
        out.externalModels.push_back(draw);
}

template <typename ScenePtr>
ExtractedRenderScene ExtractImpl(ScenePtr scenePtr, float viewportAspect, const ExtractRenderOptions& options)
{
    ExtractedRenderScene out;
    if (!scenePtr)
        return out;

    // Synchronize lazy spatial index updates once before extraction.
    const_cast<SceneSpatialIndex&>(scenePtr->SpatialIndex()).FlushDirty(*scenePtr);

    const float safeAspect = (std::max)(0.05f, viewportAspect);
    if (options.overrideCamera)
    {
        out.camera = *options.overrideCamera;
        out.hasCamera = true;
    }
    else if (const CameraComponent* cam = scenePtr->FindPrimaryCamera())
    {
        out.hasCamera = true;
        out.camera.nodeId = cam->Owner() ? cam->Owner()->Id() : InvalidNodeId;
        out.camera.eye = cam->GetEye();
        out.camera.forward = cam->GetForward();
        out.camera.right = cam->GetRight();
        out.camera.up = cam->GetUp();
        out.camera.view = cam->GetViewMatrix();
        out.camera.proj = cam->GetProjectionMatrix(safeAspect);
        MatrixMultiply(out.camera.viewProj, out.camera.view, out.camera.proj);
        out.camera.clipToSky = cam->GetClipToSkyMatrix(safeAspect);
        out.camera.fovRadians = cam->GetFovRadians();
        out.camera.nearPlane = cam->nearPlane_;
        out.camera.farPlane = cam->farPlane_;
        out.camera.clearColor = cam->clearColor_;
    }
    else if (options.fallbackCamera)
    {
        out.camera = *options.fallbackCamera;
        out.hasCamera = true;
    }

    // Collect active lights from O(K) component registry sorted by (priority desc, directional first, nodeId asc).
    struct LightEntry
    {
        const LightComponent* comp;
        NodeId id;
    };
    std::vector<LightEntry> lights;
    if (const auto* lightIds = scenePtr->ComponentNodes("Light"))
    {
        lights.reserve(lightIds->size());
        for (NodeId id : *lightIds)
        {
            const SceneNode* node = scenePtr->FindById(id);
            if (!node || !node->IsActiveInHierarchy())
                continue;
            const LightComponent* light = node->GetComponent<LightComponent>();
            if (light && light->IsEnabled())
                lights.push_back(LightEntry{light, id});
        }
    }
    std::sort(lights.begin(), lights.end(), [](const LightEntry& a, const LightEntry& b) {
        if (a.comp->priority_ != b.comp->priority_)
            return a.comp->priority_ > b.comp->priority_;
        const bool aDir = a.comp->lightType_ == LightType::Directional;
        const bool bDir = b.comp->lightType_ == LightType::Directional;
        if (aDir != bDir)
            return aDir;
        return a.id < b.id;
    });

    const std::size_t lightCount = (std::min)(lights.size(), LightRig::MaxLights);
    out.rankedLights.reserve(lights.size());
    out.lighting.candidates.reserve(lights.size());
    for (const auto& light : lights)
    {
        out.rankedLights.push_back(light.id);
        out.lighting.candidates.push_back({light.id, light.comp->ToAnalyticLight(),
            light.comp->priority_, light.comp->castShadows_});
    }
    for (std::size_t i = 0; i < lightCount; ++i)
        out.lightRig.SetLight(i, out.lighting.candidates[i].light);
    out.lightRig.SetCount(lightCount);

    if (!lights.empty())
    {
        const LightComponent* primary = lights[0].comp;
        out.hasPrimaryLight = true;
        out.primaryLight = out.lightRig.GetLight(0);
        out.primaryLightCastsShadow = primary->castShadows_;
        out.shadowBoundsRadius = primary->shadowBoundsRadius_;
        out.shadowFocusDistance = primary->shadowFocusDistance_;
        out.shadowNormalBias = primary->shadowNormalBias_;
        out.shadowDepthBias = primary->shadowBias_;
        out.shadowTexelSnapping = primary->shadowTexelSnapping_;
    }

    auto findFirstRegistered = [&](std::string_view typeName) -> decltype(scenePtr->FindById(InvalidNodeId)) {
        if (const auto* ids = scenePtr->ComponentNodes(typeName))
        {
            for (NodeId id : *ids)
            {
                auto* node = scenePtr->FindById(id);
                if (!node || !node->IsActiveInHierarchy())
                    continue;
                if (const SceneComponent* comp = node->GetComponentByType(typeName))
                {
                    if (comp->IsEnabled())
                        return node;
                }
            }
        }
        return nullptr;
    };

    if (auto* envNode = findFirstRegistered("Environment"))
    {
        if constexpr (!std::is_const_v<std::remove_pointer_t<ScenePtr>>)
        {
            out.mutableEnvironment = envNode->template GetComponent<EnvironmentComponent>();
            out.environment = out.mutableEnvironment;
        }
        else
        {
            out.environment = envNode->template GetComponent<EnvironmentComponent>();
        }
    }
    if (auto* oceanNode = findFirstRegistered("Ocean"))
        out.ocean = oceanNode->template GetComponent<OceanComponent>();
    if (auto* ppNode = findFirstRegistered("PostProcess"))
        out.postProcess = ppNode->template GetComponent<PostProcessComponent>();
    if (const auto* ids = scenePtr->ComponentNodes("ParticleSystem"))
    {
        for (const auto id : *ids)
        {
            auto* node = scenePtr->FindById(id);
            if (!node || !node->IsActiveInHierarchy())
                continue;
            auto* system = node->template GetComponent<ParticleSystemComponent>();
            if (!system || !system->IsEnabled())
                continue;
            ++out.particleSystems;
            if (out.particleSystems > 1)
                continue;
            out.particles = system;
            out.particleNode = id;
            out.particleWorld = node->WorldMatrix();
            if constexpr (!std::is_const_v<std::remove_pointer_t<ScenePtr>>)
                out.mutableParticles = system;
        }
    }
    out.proceduralAssets = &scenePtr->ProceduralAssets();
    if (const auto* ids = scenePtr->ComponentNodes("ParticleEffect"))
    {
        for (const auto id : *ids)
        {
            auto* node = scenePtr->FindById(id);
            if (!node || !node->IsActiveInHierarchy())
                continue;
            auto* effect = node->template GetComponent<ParticleEffectComponent>();
            if (!effect || !effect->IsEnabled())
                continue;
            const auto* asset = out.proceduralAssets->FindEffect(effect->effect_);
            if (!asset)
                continue;
            const auto& world = node->WorldMatrix();
            out.effects.push_back({id, world, effect->triggered_ ? effect->triggerWorld_ : world, asset, effect});
        }
    }

    // Collect terrains from O(K) registry.
    if (const auto* terrainIds = scenePtr->ComponentNodes("Terrain"))
    {
        for (NodeId id : *terrainIds)
        {
            auto* node = scenePtr->FindById(id);
            if (!node || !node->IsActiveInHierarchy())
                continue;
            auto* terrain = node->template GetComponent<TerrainComponent>();
            if (!terrain || !terrain->IsEnabled() || !terrain->visible_)
                continue;
            ExtractedTerrainDraw td;
            td.nodeId = node->Id();
            td.node = node;
            td.terrain = terrain;
            if constexpr (!std::is_const_v<std::remove_pointer_t<ScenePtr>>)
                td.mutableTerrain = terrain;
            td.worldBounds = node->WorldBounds(false);
            out.terrains.push_back(td);
        }
    }

    // Seed global scene bounds from BVH (geometry categories only, excluding light range spheres)
    // so shadow fit remains stable even when models are outside the camera frustum.
    const AABB globalBounds = scenePtr->SpatialIndex().GlobalBounds(
        SPATIAL_MODEL | SPATIAL_INSTANCED | SPATIAL_TERRAIN);
    if (SceneSpatialIndex::IsValidBounds(globalBounds))
        out.sceneBounds = globalBounds;

    // Collect models via dynamic BVH frustum query (or full walk when frustum culling is disabled / no camera).
    if (out.hasCamera && options.enableFrustumCulling && !ScopedSurfacePreparation::all)
    {
        std::vector<NodeId> candidateIds;
        const SpatialFrustumPlanes frustum = SpatialFrustumPlanes::FromViewProj(out.camera.viewProj);
        scenePtr->SpatialIndex().QueryFrustum(frustum, SPATIAL_MODEL,
            [&](NodeId id, const AABB&) { candidateIds.push_back(id); });
        std::unordered_set<NodeId> seen(candidateIds.begin(), candidateIds.end());
        const auto& pending = scenePtr->SpatialIndex().PendingBoundsNodes();
        if (!pending.empty())
        {
            for (NodeId id : pending)
            {
                if (seen.insert(id).second)
                    candidateIds.push_back(id);
            }
        }
        // Keep deterministic node-ID submission order across frames and backends.
        std::sort(candidateIds.begin(), candidateIds.end());
        for (NodeId id : candidateIds)
        {
            if (auto* node = scenePtr->FindById(id))
            {
                if (node->IsActiveInHierarchy())
                    AppendModelDraw<ScenePtr>(out, *node);
            }
        }

        // Also gather off-frustum active instanced containers so GpuDrivenScene stays
        // camera-invariant (zero re-uploads on camera motion, full off-frustum shadows,
        // and rock-solid FreezeCulling camera fly-around).
        if (const auto* instIds = scenePtr->ComponentNodes("Instance"))
        {
            std::vector<NodeId> offFrustumIds;
            for (NodeId id : *instIds)
            {
                if (seen.find(id) == seen.end())
                    offFrustumIds.push_back(id);
            }
            std::sort(offFrustumIds.begin(), offFrustumIds.end());
            for (NodeId id : offFrustumIds)
            {
                auto* node = scenePtr->FindById(id);
                if (!node || !node->IsActiveInHierarchy())
                    continue;
                auto* model = node->template GetComponent<ModelComponent>();
                auto* inst = node->template GetComponent<InstanceComponent>();
                if (!model || !model->IsEnabled() || !model->visible_ || !inst || !inst->IsEnabled())
                    continue;
                if (model->source_ != ModelSource::Primitive && model->source_ != ModelSource::GltfStatic &&
                    model->source_ != ModelSource::Procedural && model->source_ != ModelSource::CatalogAsset)
                    continue;
                ExtractedModelDraw draw;
                draw.nodeId = node->Id();
                draw.node = node;
                draw.model = model;
                if constexpr (!std::is_const_v<std::remove_pointer_t<ScenePtr>>)
                {
                    draw.mutableModel = model;
                    draw.mutableInstances = inst;
                }
                draw.instances = inst;
                inst->EnsureGenerated(model->LocalBounds());
                draw.instanceCount = inst->InstanceCount();
                draw.lodGroup = ModelLodGroup(*node);
                draw.world = node->WorldMatrix();
                draw.normalTransform = node->WorldNormalMatrix();
                draw.worldBounds = node->WorldBounds(false);
                out.offFrustumInstancedModels.push_back(draw);
            }
        }
    }
    else
    {
        if constexpr (!std::is_const_v<std::remove_pointer_t<ScenePtr>>)
        {
            scenePtr->VisitPreOrder([&](SceneNode& node) {
                if (node.IsActiveInHierarchy())
                    AppendModelDraw<ScenePtr>(out, node);
            });
        }
        else
        {
            scenePtr->VisitPreOrder([&](const SceneNode& node) {
                if (node.IsActiveInHierarchy())
                    AppendModelDraw<ScenePtr>(out, node);
            });
        }
    }

    out.spatialStats = scenePtr->SpatialIndex().Stats();
    return out;
}

} // namespace

ExtractedRenderScene ExtractRenderScene(Scene& scene, float viewportAspect)
{
    return ExtractImpl(&scene, viewportAspect, ExtractRenderOptions{});
}

ExtractedRenderScene ExtractRenderScene(const Scene& scene, float viewportAspect)
{
    return ExtractImpl(&scene, viewportAspect, ExtractRenderOptions{});
}

ExtractedRenderScene ExtractRenderScene(Scene& scene, float viewportAspect, const ExtractRenderOptions& options)
{
    return ExtractImpl(&scene, viewportAspect, options);
}

ExtractedRenderScene ExtractRenderScene(const Scene& scene, float viewportAspect, const ExtractRenderOptions& options)
{
    return ExtractImpl(&scene, viewportAspect, options);
}

AABB ExtractedRenderScene::DirectionalShadowBounds(const AABB& external) const
{
    if (hasCamera && shadowFocusDistance > 0)
    {
        const auto center = camera.eye + camera.forward * shadowFocusDistance;
        const Vector3f extent(shadowBoundsRadius, shadowBoundsRadius, shadowBoundsRadius);
        return AABB(center - extent, center + extent);
    }
    AABB bounds = sceneBounds;
    if (SceneSpatialIndex::IsValidBounds(external))
        bounds.Merge(external);
    return bounds;
}

std::vector<ExtractedModelDraw> ExtractShadowOnlyModels(const Scene& scene,
    const AABB& shadowBounds, const ExtractedRenderScene& extracted)
{
    std::vector<ExtractedModelDraw> out;
    if (!SceneSpatialIndex::IsValidBounds(shadowBounds))
        return out;

    const_cast<SceneSpatialIndex&>(scene.SpatialIndex()).FlushDirty(scene);

    std::unordered_set<NodeId> alreadyCollected;
    alreadyCollected.reserve(extracted.dynamicModels.size() + extracted.externalModels.size());
    for (const auto& d : extracted.dynamicModels)
        alreadyCollected.insert(d.nodeId);
    for (const auto& d : extracted.externalModels)
        alreadyCollected.insert(d.nodeId);

    std::vector<NodeId> extraIds;
    scene.SpatialIndex().QueryAabb(shadowBounds, SPATIAL_MODEL, [&](NodeId id, const AABB&) {
        if (alreadyCollected.find(id) == alreadyCollected.end())
            extraIds.push_back(id);
    });
    std::sort(extraIds.begin(), extraIds.end());

    out.reserve(extraIds.size());
    for (NodeId id : extraIds)
    {
        const SceneNode* node = scene.FindById(id);
        if (!node || !node->IsActiveInHierarchy())
            continue;
        const auto* model = node->GetComponent<ModelComponent>();
        if (!model || !model->IsEnabled() || !model->visible_ || !model->castShadow_)
            continue;
        if (model->source_ != ModelSource::Primitive && model->source_ != ModelSource::GltfStatic &&
            model->source_ != ModelSource::Procedural && model->source_ != ModelSource::CatalogAsset)
            continue;

        ExtractedModelDraw draw;
        draw.nodeId = id;
        draw.node = node;
        draw.model = model;
        if (const auto* inst = node->GetComponent<InstanceComponent>(); inst && inst->IsEnabled())
        {
            draw.instances = inst;
            inst->EnsureGenerated(model->LocalBounds());
            draw.instanceCount = inst->InstanceCount();
        }
        draw.lodGroup = ModelLodGroup(*node);
        draw.world = node->WorldMatrix();
        draw.normalTransform = node->WorldNormalMatrix();
        draw.worldBounds = node->WorldBounds(false);
        out.push_back(draw);
    }
    return out;
}

} // namespace Aurora
