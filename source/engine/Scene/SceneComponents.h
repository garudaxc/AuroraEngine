#pragma once

#include "Render/Environment/AtmosphereFog.h"
#include "Render/PostProcess/BloomPass.h"
#include "Render/Environment/InfiniteGround.h"
#include "Render/Lighting/LightRig.h"
#include "Render/Diagnostics/RenderVisualization.h"
#include "Render/Lighting/RtaoPass.h"
#include "Render/Lighting/RtShadowPass.h"
#include "Render/Environment/StudioEnvironment.h"
#include "Scene/AABB.h"
#include "Scene/SceneComponent.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace Aurora
{

enum class CameraProjection : std::uint8_t
{
    Perspective = 0,
    Orthographic = 1,
};

enum class CameraRigMode : std::uint8_t
{
    Free = 0,
    Orbit = 1,
    Follow = 2,
};

class CameraComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    nlohmann::json SerializeSource() const override;
    bool Deserialize(const nlohmann::json& data, std::string& error) override;

    // Projection & view parameters
    bool isPrimary_ = true;
    CameraProjection projection_ = CameraProjection::Perspective;
    float fovDeg_ = 60.0f;
    float nearPlane_ = 0.05f;
    float farPlane_ = 1000.0f;
    float orthoWidth_ = 10.0f;
    float orthoHeight_ = 10.0f;
    bool autoClipPlanes_ = false;
    Vector4f clearColor_{0.07f, 0.09f, 0.12f, 1.0f};

    // Unified rig parameters (right-handed Z-up)
    CameraRigMode rigMode_ = CameraRigMode::Free;
    Vector3f orbitTarget_ = Vector3f::ZERO;
    Vector3f orbitGoalTarget_ = Vector3f::ZERO;
    float orbitDistance_ = 4.5f;
    float orbitTargetDistance_ = 4.5f;
    float orbitYaw_ = -Mathf::HALF_PI;
    float orbitPitch_ = 0.3f;
    float orbitRoll_ = 0.0f; // Radians towards camera right, around the forward axis.
    float orbitGoalYaw_ = -Mathf::HALF_PI;
    float orbitGoalPitch_ = 0.3f;
    float minPitch_ = -1.55f;
    float maxPitch_ = 1.55f;
    float minDistance_ = 0.05f;
    float maxDistance_ = 250.0f;
    float minEyeZ_ = -1000.0f;
    float smoothRate_ = 0.0f; // 0 = immediate (snap)
    bool collisionEnabled_ = true;
    float collisionProbeRadius_ = 0.22f;
    float collisionMinDistance_ = 0.65f;
    float collisionRecoverRate_ = 10.0f;
    float terrainClearance_ = 0.25f;
    float resolvedOrbitDistance_ = 4.5f;

    float GetFovRadians() const { return fovDeg_ * (Mathf::PI / 180.0f); }
    float GetFocalLengthMm() const;
    void SetFocalLengthMm(float mm);

    Vector3f GetEye() const;
    Vector3f GetForward() const;
    Vector3f GetRight() const;
    Vector3f GetUp() const;
    Vector3f GetForwardXY() const;
    Vector3f GetRightXY() const;

    Matrix4f GetViewMatrix() const;
    Matrix4f GetProjectionMatrix(float aspect) const;
    Matrix4f GetViewProjectionMatrix(float aspect) const;
    Matrix4f GetClipToSkyMatrix(float aspect) const;

    void ClampRigAngles();
    void SyncNodeFromRig();
    void SyncRigFromNode();
    void StepRig(float dt);
    void AddOrbitDelta(float deltaYaw, float deltaPitch, bool immediate = true);
    void AddZoomDelta(float wheelSteps, bool immediate = true);
    void PanOrbit(float deltaScreenX, float deltaScreenY, float viewportWidth, float viewportHeight);
    bool AlignAxis(std::string_view axis);
    void FitBounds(const AABB& bounds, float aspect);
};

class LightComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    LightType lightType_ = LightType::Directional;
    Vector3f color_{1.0f, 1.0f, 1.0f};
    float intensity_ = 2.5f;
    float range_ = 15.0f;
    float sourceRadius_ = 0.12f;
    float boxWidth_ = 1.0f, boxHeight_ = 1.0f;
    unsigned lightMask_ = 0xffff, shadowMask_ = 0xffff;
    float innerConeDeg_ = 25.0f;
    float outerConeDeg_ = 40.0f;
    bool castShadows_ = false;
    float shadowBias_ = 0.00025f;
    float shadowNormalBias_ = 1.5f;
    float shadowBoundsRadius_ = 4.5f;
    float shadowFocusDistance_ = 0.0f;
    bool shadowTexelSnapping_ = true;
    int priority_ = 0;

    // Direction from shaded surface toward the light (opposite of node forward +Y).
    Vector3f DirectionToLight() const;
    bool SetDirectionToLight(const Vector3f& dir, std::string& error);
    AnalyticLight ToAnalyticLight() const;
};

enum class ModelSource : std::uint8_t
{
    Empty = 0,
    Primitive = 1,
    GltfStatic = 2,
    GltfSkinned = 3,
    External = 4,
    Procedural = 5,
    CatalogAsset = 6,
};

enum class PrimitiveKind : std::uint8_t
{
    Box = 0,
    Sphere = 1,
    Plane = 2,
    Cylinder = 3,
    Cone = 4,
};

enum class ModelSurfaceMode : std::uint8_t
{
    Material = 0,
    Solid = 1,
    Checker = 2,
    VertexColor = 3,
};

enum class ModelWireframeMode : std::uint8_t
{
    Off = 0,
    Overlay = 1,
    Only = 2,
};

struct PrefabGeometry;

class ModelComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    bool visible_ = true;
    ModelSource source_ = ModelSource::Empty;
    PrimitiveKind primitiveKind_ = PrimitiveKind::Box;
    Vector3f primitiveSize_{1.0f, 1.0f, 1.0f};
    unsigned primitiveSegments_ = 24;
    std::string assetPath_;
    std::string externalKey_;
    std::string proceduralAsset_;
    std::shared_ptr<const PrefabGeometry> prefabGeometry_;
    std::string prefabMaterialVariant_;
    // Assembly sphere in group-local coordinates. The same geometry may have different siblings or poses.
    Vector4f prefabLodSphere_{0, 0, 0, 0};
    nlohmann::json proceduralParams_ = nlohmann::json::object();
    std::string proceduralMaterial_;
    nlohmann::json proceduralMaterialOverrides_ = nlohmann::json::object();

    unsigned lightMask_ = 0xffff, shadowMask_ = 0xffff;
    bool castShadow_ = true;
    bool receiveShadow_ = true;
    ModelSurfaceMode surfaceMode_ = ModelSurfaceMode::Material;
    ModelWireframeMode wireframeMode_ = ModelWireframeMode::Off;

    bool overrideMaterial_ = false;
    Vector4f baseColor_{0.8f, 0.8f, 0.8f, 1.0f};
    float metallic_ = 0.0f;
    float roughness_ = 0.5f;
    bool planarReceiver_ = false;
    bool ssrReceiver_ = false;
    bool reflectionVisible_ = true;
    Vector3f emissive_ = Vector3f::ZERO;
    int forcedLod_ = -1; // -1 = automatic screen-size LOD selection

    // Read-only runtime bounds & mesh stats populated by loader/renderer.
    AABB localBounds_;
    std::uint64_t vertexCount_ = 0;
    std::uint64_t triangleCount_ = 0;
    std::uint64_t subMeshCount_ = 0;
    std::uint64_t materialCount_ = 0;
    std::uint32_t lodCount_ = 1;
    std::uint32_t activeLod_ = 0;
    bool hasSkeleton_ = false;

    mutable bool geometryDirty_ = true;
    mutable std::uint64_t geometryRevision_ = 1;

    AABB LocalBounds() const { return localBounds_; }
    void MarkGeometryDirty();
    void SetStats(const AABB& bounds, std::uint64_t verts, std::uint64_t tris,
        std::uint64_t subMeshes = 1, std::uint64_t mats = 1, bool skinned = false);

    // Optional host hook used by the "load_asset" action.
    std::function<bool(ModelComponent&, const std::string& path, std::string& error)> onLoadAsset;
};

enum class SceneEnvironmentMode : std::uint8_t
{
    Studio = 0,
    OutdoorDay = 1,
    Hdri = 2,
    PhysicalSky = 3,
};

struct PhysicalAtmosphereSettings
{
    float seaLevelM = 0.0f;
    float lightingAltitudeM = 0.0f;
    float aerosolScale = 1.0f;
    Vector3f groundAlbedo{0.18f, 0.18f, 0.18f};
};

struct CloudSettings
{
    bool enabled = false;
    unsigned seed = 17;
    float coverage = 0.55f;
    float baseAltitudeM = 1500.0f;
    float topAltitudeM = 2500.0f;
    float extinctionPerM = 0.008f;
};

struct CsmSettings
{
    bool enabled = false;
    float distanceM = 300.0f;
};

struct ForwardPlusSettings
{
    bool enabled = false;
};

struct ReflectionSettings
{
    bool planar = false;
    bool ssr = false;
    float planeHeight = 0.f;
    float scale = .5f;
    float mobileScale = .25f;
    float filterStrength = 1.f;
    float ssrDistance = 30.f;
    float ssrThickness = .08f;
};

class EnvironmentComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    bool Deserialize(const nlohmann::json& data, std::string& error) override;
    bool ApplyPatch(const nlohmann::json& patch, bool dryRun, std::string& error) override;

    SceneEnvironmentMode mode_ = SceneEnvironmentMode::Studio;
    std::string hdrPath_;
    std::string diffuseHdrPath_;
    float diffuseGain_ = 1.0f;
    float radianceGain_ = 1.0f;
    std::string sunNode_;
    PhysicalAtmosphereSettings atmosphere_;
    CloudSettings clouds_;
    bool showSky_ = true;
    EnvironmentSettings settings_;
    FogSettings fog_;
    bool infiniteGroundEnabled_ = false;
    InfiniteGroundSettings ground_;

    bool IsEnvironmentDirty() const { return environmentDirty_; }
    void MarkEnvironmentDirty() { environmentDirty_ = true; }
    bool ConsumeEnvironmentDirty();

private:
    bool environmentDirty_ = true;
};

// The ocean spans world XY at the atmosphere's sea level. Wave direction is
// measured from +Y towards +X, independently of the owner's local transform.
class OceanComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    unsigned seed_ = 431;
    int preset_ = 2;
    float directionDeg_ = 0;
    float amplitude_ = 1;
    float choppiness_ = 1;
    float foam_ = 1;
    float detail_ = 1;
    int performance_ = -1;

    // Zero inherits from the selected sea state. A zero crossing angle is
    // meaningful, so only the angle uses a different sentinel.
    float windHs_ = 0;
    float windTp_ = 0;
    float windSpread_ = 0;
    float windGamma_ = 0;
    float swellHs_ = 0;
    float swellTp_ = 0;
    float swellSpread_ = 0;
    float swellGamma_ = 0;
    float swellAngleDeg_ = -360;
};

enum class SceneShadowMode : std::uint8_t
{
    Off = 0,
    ShadowMap = 1,
    RayTraced = 2,
};

class PostProcessComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    float exposureEv_ = 0.0f;
    bool fxaaEnabled_ = true;
    BloomSettings bloom_{};
    RenderVisualizationMode visualizationMode_ = RenderVisualizationMode::Lit;
    SceneShadowMode shadowMode_ = SceneShadowMode::ShadowMap;
    CsmSettings csm_;
    ForwardPlusSettings forwardPlus_;
    ReflectionSettings reflections_;
    unsigned localShadowSize_ = 0; // Forward+ local shadow tile edge, 0 disables the atlas.
    RtaoSettings rtao_{};
    RtShadowSettings rtShadow_{};
};

class ParticleEffectComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;
    nlohmann::json SerializeSource() const override;
    bool Deserialize(const nlohmann::json& data, std::string& error) override;

    // Only the host's simulation step advances the clock, never a render request.
    void Advance(float dt);
    void CaptureTrigger();
    void Restart();
    std::string effect_, solo_, mute_;
    unsigned seed_ = 1, tick_ = 0;
    float timeScale_ = 1, scale_ = 1;
    Vector4f tint_{1,1,1,1};
    bool paused_ = false, triggered_ = false;
    double remainder_ = 0, stop_ = -1;
    Matrix4f triggerWorld_ = Matrix4f::IDENTITY;
};

class ParticleSystemComponent final : public SceneComponent
{
public:
    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    unsigned count_ = 1000000;
    float gasRatio_ = 0.2f;
    unsigned seed_ = 42;
    bool paused_ = false;
    float timeScale_ = 1.0f;
    float gravity_ = 16.0f;
    float innerRadius_ = 1.2f;
    float outerRadius_ = 14.0f;
    float disturbance_ = 0.16f;
    float drag_ = 0.024f;
    float thickness_ = 0.16f;
    Vector4f gasSizeRange_{0.08f, 0.40f, 0.035f, 0.13f};
    Vector4f dustSizeRange_{0.007f, 0.024f, 0.015f, 2.6f};
    Vector4f gasColorLow_{0.15f, 0.075f, 0.68f, 0.68f};
    Vector4f gasColorHigh_{0.08f, 0.57f, 1.0f, 0.95f};
    Vector4f dustColorLow_{0.96f, 0.43f, 0.14f, 0.58f};
    Vector4f dustColorHigh_{0.46f, 0.67f, 1.0f, 0.93f};
    float gasOpacity_ = 1.0f;
    float simTime_ = 0.0f;

    bool resetRequested_ = true;
    bool appearanceDirty_ = false;

    void RequestReset() { resetRequested_ = true; simTime_ = 0.0f; }
    void MarkAppearanceDirty() { appearanceDirty_ = true; }
};

// Shared enum descriptors for UI / samples / serialization.
const EnumDesc& GetCameraProjectionEnum();
const EnumDesc& GetCameraRigModeEnum();
const EnumDesc& GetLightTypeEnum();
const EnumDesc& GetModelSourceEnum();
const EnumDesc& GetPrimitiveKindEnum();
const EnumDesc& GetModelSurfaceModeEnum();
const EnumDesc& GetModelWireframeModeEnum();
const EnumDesc& GetSceneEnvironmentModeEnum();
const EnumDesc& GetSceneShadowModeEnum();

} // namespace Aurora
