#include "Render/SceneRenderExtractor.h"

#include <algorithm>

namespace Aurora
{
namespace
{

template <typename ScenePtr>
ExtractedRenderScene ExtractImpl(ScenePtr scenePtr, float viewportAspect)
{
    ExtractedRenderScene out;
    if (!scenePtr)
        return out;

    const float safeAspect = (std::max)(0.05f, viewportAspect);
    if (const CameraComponent* cam = scenePtr->FindPrimaryCamera())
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

    // Collect active lights sorted by (priority desc, directional first, nodeId asc).
    struct LightEntry
    {
        const LightComponent* comp;
        NodeId id;
    };
    std::vector<LightEntry> lights;
    for (const LightComponent* light : scenePtr->template FindComponents<LightComponent>(true))
    {
        lights.push_back(LightEntry{light, light->Owner() ? light->Owner()->Id() : InvalidNodeId});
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
    for (const auto& light : lights)
        out.rankedLights.push_back(light.id);
    for (std::size_t i = 0; i < lightCount; ++i)
        out.lightRig.SetLight(i, lights[i].comp->ToAnalyticLight());
    out.lightRig.SetCount(lightCount);

    if (!lights.empty())
    {
        const LightComponent* primary = lights[0].comp;
        out.hasPrimaryLight = true;
        out.primaryLight = out.lightRig.GetLight(0);
        out.primaryLightCastsShadow = primary->castShadows_;
        out.shadowBoundsRadius = primary->shadowBoundsRadius_;
        out.shadowNormalBias = primary->shadowNormalBias_;
        out.shadowDepthBias = primary->shadowBias_;
        out.shadowTexelSnapping = primary->shadowTexelSnapping_;
    }

    if constexpr (!std::is_const_v<std::remove_pointer_t<ScenePtr>>)
    {
        out.mutableEnvironment = scenePtr->template FindFirstComponent<EnvironmentComponent>(true);
        out.environment = out.mutableEnvironment;
    }
    else
    {
        out.environment = scenePtr->template FindFirstComponent<EnvironmentComponent>(true);
    }

    out.postProcess = scenePtr->template FindFirstComponent<PostProcessComponent>(true);
    out.particles = scenePtr->template FindFirstComponent<ParticleSystemComponent>(true);
    out.proceduralAssets = &scenePtr->ProceduralAssets();

    // Collect models & terrains
    auto collectNode = [&out](auto& node) {
        if (!node.IsActiveInHierarchy())
            return;
        if (auto* terrain = node.template GetComponent<TerrainComponent>())
        {
            if (terrain->IsEnabled() && terrain->visible_)
            {
                ExtractedTerrainDraw td;
                td.nodeId = node.Id();
                td.node = &node;
                td.terrain = terrain;
                if constexpr (!std::is_const_v<std::remove_reference_t<decltype(node)>>)
                    td.mutableTerrain = terrain;
                td.worldBounds = node.WorldBounds(false);
                out.terrains.push_back(td);
            }
        }
        auto* model = node.template GetComponent<ModelComponent>();
        if (!model || !model->IsEnabled() || !model->visible_)
            return;

        ExtractedModelDraw draw;
        draw.nodeId = node.Id();
        draw.node = &node;
        draw.model = model;
        if constexpr (!std::is_const_v<std::remove_reference_t<decltype(node)>>)
            draw.mutableModel = model;
        auto* inst = node.template GetComponent<InstanceComponent>();
        if (inst && inst->IsEnabled())
        {
            draw.instances = inst;
            if constexpr (!std::is_const_v<std::remove_reference_t<decltype(node)>>)
                draw.mutableInstances = inst;
            inst->EnsureGenerated(model->LocalBounds());
            draw.instanceCount = inst->InstanceCount();
        }
        draw.world = node.WorldMatrix();
        draw.normalTransform = node.WorldNormalMatrix();
        draw.worldBounds = node.WorldBounds(false);
        out.sceneBounds.Merge(draw.worldBounds);

        if (model->source_ == ModelSource::Primitive || model->source_ == ModelSource::GltfStatic ||
            model->source_ == ModelSource::Procedural || model->source_ == ModelSource::CatalogAsset)
            out.dynamicModels.push_back(draw);
        else if (model->source_ == ModelSource::External || model->source_ == ModelSource::GltfSkinned)
            out.externalModels.push_back(draw);
    };
    if constexpr (!std::is_const_v<std::remove_pointer_t<ScenePtr>>)
        scenePtr->VisitPreOrder([&](SceneNode& node) { collectNode(node); });
    else
        scenePtr->VisitPreOrder([&](const SceneNode& node) { collectNode(node); });

    return out;
}

} // namespace

ExtractedRenderScene ExtractRenderScene(Scene& scene, float viewportAspect)
{
    return ExtractImpl(&scene, viewportAspect);
}

ExtractedRenderScene ExtractRenderScene(const Scene& scene, float viewportAspect)
{
    return ExtractImpl(&scene, viewportAspect);
}

} // namespace Aurora
