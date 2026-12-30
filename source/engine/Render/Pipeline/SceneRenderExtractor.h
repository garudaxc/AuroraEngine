#pragma once

#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "Render/Lighting/ClusteredLighting.h"
#include "Scene/AABB.h"
#include "Scene/InstanceComponent.h"
#include "Scene/LODGroupComponent.h"
#include "Scene/Scene.h"
#include "Scene/SceneComponents.h"
#include "Scene/SceneSpatialIndex.h"
#include "Scene/TerrainComponent.h"

#include <memory>
#include <vector>

namespace Aurora
{
struct MaterialTextureStatus;

// Explicit diagnostic waits can request active off-camera surfaces as well.
// This scope never changes camera or scene state.
struct ScopedSurfacePreparation
{
    inline static thread_local bool all = false;
    const bool previous = all;
    explicit ScopedSurfacePreparation(bool enable) { all = enable; }
    ~ScopedSurfacePreparation() { all = previous; }
};

struct ExtractedCamera
{
    NodeId nodeId = InvalidNodeId;
    Vector3f eye = Vector3f::ZERO;
    Vector3f forward = Vector3f::UNIT_Y;
    Vector3f right = Vector3f::UNIT_X;
    Vector3f up = Vector3f::UNIT_Z;
    Matrix4f view = Matrix4f::IDENTITY;
    Matrix4f proj = Matrix4f::IDENTITY;
    Matrix4f viewProj = Matrix4f::IDENTITY;
    Matrix4f clipToSky = Matrix4f::IDENTITY;
    float fovRadians = Mathf::PI / 3.0f;
    float nearPlane = 0.05f;
    float farPlane = 1000.0f;
    Vector4f clearColor{0.07f, 0.09f, 0.12f, 1.0f};
};

struct ExtractedModelDraw
{
    NodeId nodeId = InvalidNodeId;
    const SceneNode* node = nullptr;
    const ModelComponent* model = nullptr;
    ModelComponent* mutableModel = nullptr;
    const InstanceComponent* instances = nullptr;
    InstanceComponent* mutableInstances = nullptr;
    const LODGroupComponent* lodGroup = nullptr;
    Matrix4f world = Matrix4f::IDENTITY;
    Matrix4f normalTransform = Matrix4f::IDENTITY;
    AABB worldBounds;
    bool meshReady = false;
    mutable bool shadowCaster = false;
    mutable std::uint32_t submittedDraws = 0;
    mutable std::uint32_t solidDraws = 0;
    mutable std::uint32_t instanceCount = 0;
    mutable std::uint32_t lodCount = 1;
    mutable std::uint32_t activeLod = 0;
    std::shared_ptr<const MaterialTextureStatus> textureStatus;
};

struct ExtractedTerrainDraw
{
    NodeId nodeId = InvalidNodeId;
    const SceneNode* node = nullptr;
    const TerrainComponent* terrain = nullptr;
    TerrainComponent* mutableTerrain = nullptr;
    AABB worldBounds;
    mutable bool ready = false;
    mutable bool shadowCaster = false;
    mutable std::uint32_t submittedDraws = 0;
    mutable std::uint32_t visiblePatches = 0;
    mutable std::uint64_t renderedTriangles = 0;
};

struct ExtractedEffect
{
    NodeId nodeId;
    Matrix4f world, triggerWorld;
    const ParticleEffectAsset* asset;
    const ParticleEffectComponent* component;
};

struct ExtractedRenderScene
{
    ExtractedCamera camera;
    bool hasCamera = false;

    LightRig lightRig;
    ViewLights lighting;
    std::vector<NodeId> rankedLights;
    AnalyticLight primaryLight;
    bool hasPrimaryLight = false;
    bool primaryLightCastsShadow = false;
    float shadowBoundsRadius = 4.5f;
    float shadowFocusDistance = 0.0f;
    float shadowNormalBias = 1.5f;
    float shadowDepthBias = 0.00025f;
    bool shadowTexelSnapping = true;

    const EnvironmentComponent* environment = nullptr;
    EnvironmentComponent* mutableEnvironment = nullptr;
    const OceanComponent* ocean = nullptr;
    const PostProcessComponent* postProcess = nullptr;
    const ParticleSystemComponent* particles = nullptr;
    ParticleSystemComponent* mutableParticles = nullptr;
    NodeId particleNode = InvalidNodeId;
    Matrix4f particleWorld = Matrix4f::IDENTITY;
    unsigned particleSystems = 0;
    std::vector<ExtractedEffect> effects;
    const ProceduralAssetLibrary* proceduralAssets = nullptr;

    std::vector<ExtractedModelDraw> dynamicModels;  // Primitive, GltfStatic, Procedural & CatalogAsset
    std::vector<ExtractedModelDraw> offFrustumInstancedModels; // Active instanced containers outside camera frustum (for GPU shadow/freeze stability)
    std::vector<ExtractedModelDraw> externalModels; // External & GltfSkinned
    std::vector<ExtractedTerrainDraw> terrains;
    AABB sceneBounds;
    SpatialIndexStats spatialStats;

    // A positive focus distance fits the shadow map around the camera's subject.
    // Zero keeps the stable whole-scene fit including external casters.
    AABB DirectionalShadowBounds(const AABB& external = {}) const;
};

struct ExtractRenderOptions
{
    bool enableFrustumCulling = true;
    const ExtractedCamera* fallbackCamera = nullptr;
    const ExtractedCamera* overrideCamera = nullptr;
};

ExtractedRenderScene ExtractRenderScene(Scene& scene, float viewportAspect);
ExtractedRenderScene ExtractRenderScene(const Scene& scene, float viewportAspect);
ExtractedRenderScene ExtractRenderScene(Scene& scene, float viewportAspect, const ExtractRenderOptions& options);
ExtractedRenderScene ExtractRenderScene(const Scene& scene, float viewportAspect, const ExtractRenderOptions& options);

// Extracts active models overlapping shadowBounds that were not already collected in extracted (prevents off-frustum shadow loss).
std::vector<ExtractedModelDraw> ExtractShadowOnlyModels(const Scene& scene,
    const AABB& shadowBounds, const ExtractedRenderScene& extracted);

} // namespace Aurora
