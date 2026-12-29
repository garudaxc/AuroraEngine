#include "Scene/SceneComponents.h"
#include "Scene/Scene.h"
#include "Scene/SceneNode.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Aurora
{
namespace
{

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
constexpr float kHalfSensorHeightMm = 12.0f; // 36x24mm full-frame sensor vertical half-size.

Vector3f SafeUnit(const Vector3f& v, const Vector3f& fallback)
{
    const float lenSq = v.LengthSQ();
    if (lenSq > 1e-10f && std::isfinite(lenSq))
        return v * (1.0f / std::sqrt(lenSq));
    return fallback;
}

float WrapAnglePi(float angle)
{
    const float twoPi = 2.0f * Mathf::PI;
    while (angle > Mathf::PI)
        angle -= twoPi;
    while (angle < -Mathf::PI)
        angle += twoPi;
    return angle;
}

} // namespace

const EnumDesc& GetCameraProjectionEnum()
{
    static const EnumDesc desc{"CameraProjection", {
        {"perspective", static_cast<std::int64_t>(CameraProjection::Perspective)},
        {"orthographic", static_cast<std::int64_t>(CameraProjection::Orthographic)},
    }};
    return desc;
}

const EnumDesc& GetCameraRigModeEnum()
{
    static const EnumDesc desc{"CameraRigMode", {
        {"free", static_cast<std::int64_t>(CameraRigMode::Free)},
        {"orbit", static_cast<std::int64_t>(CameraRigMode::Orbit)},
        {"follow", static_cast<std::int64_t>(CameraRigMode::Follow)},
    }};
    return desc;
}

const EnumDesc& GetLightTypeEnum()
{
    static const EnumDesc desc{"LightType", {
        {"directional", static_cast<std::int64_t>(LightType::Directional)},
        {"point", static_cast<std::int64_t>(LightType::Point)},
        {"spot", static_cast<std::int64_t>(LightType::Spot)},
        {"box", static_cast<std::int64_t>(LightType::Box)},
    }};
    return desc;
}

const EnumDesc& GetModelSourceEnum()
{
    static const EnumDesc desc{"ModelSource", {
        {"empty", static_cast<std::int64_t>(ModelSource::Empty)},
        {"primitive", static_cast<std::int64_t>(ModelSource::Primitive)},
        {"gltf_static", static_cast<std::int64_t>(ModelSource::GltfStatic)},
        {"gltf_skinned", static_cast<std::int64_t>(ModelSource::GltfSkinned)},
        {"external", static_cast<std::int64_t>(ModelSource::External)},
        {"procedural", static_cast<std::int64_t>(ModelSource::Procedural)},
        {"catalog_asset", static_cast<std::int64_t>(ModelSource::CatalogAsset)},
    }};
    return desc;
}

const EnumDesc& GetPrimitiveKindEnum()
{
    static const EnumDesc desc{"PrimitiveKind", {
        {"box", static_cast<std::int64_t>(PrimitiveKind::Box)},
        {"sphere", static_cast<std::int64_t>(PrimitiveKind::Sphere)},
        {"plane", static_cast<std::int64_t>(PrimitiveKind::Plane)},
        {"cylinder", static_cast<std::int64_t>(PrimitiveKind::Cylinder)},
        {"cone", static_cast<std::int64_t>(PrimitiveKind::Cone)},
    }};
    return desc;
}

const EnumDesc& GetModelSurfaceModeEnum()
{
    static const EnumDesc desc{"ModelSurfaceMode", {
        {"material", static_cast<std::int64_t>(ModelSurfaceMode::Material)},
        {"solid", static_cast<std::int64_t>(ModelSurfaceMode::Solid)},
        {"checker", static_cast<std::int64_t>(ModelSurfaceMode::Checker)},
        {"vertex-color", static_cast<std::int64_t>(ModelSurfaceMode::VertexColor)},
    }};
    return desc;
}

const EnumDesc& GetModelWireframeModeEnum()
{
    static const EnumDesc desc{"ModelWireframeMode", {
        {"off", static_cast<std::int64_t>(ModelWireframeMode::Off)},
        {"overlay", static_cast<std::int64_t>(ModelWireframeMode::Overlay)},
        {"only", static_cast<std::int64_t>(ModelWireframeMode::Only)},
    }};
    return desc;
}

const EnumDesc& GetSceneEnvironmentModeEnum()
{
    static const EnumDesc desc{"SceneEnvironmentMode", {
        {"studio", static_cast<std::int64_t>(SceneEnvironmentMode::Studio)},
        {"outdoor", static_cast<std::int64_t>(SceneEnvironmentMode::OutdoorDay)},
        {"hdri", static_cast<std::int64_t>(SceneEnvironmentMode::Hdri)},
        {"physical_sky", static_cast<std::int64_t>(SceneEnvironmentMode::PhysicalSky)},
    }};
    return desc;
}

const EnumDesc& GetSceneShadowModeEnum()
{
    static const EnumDesc desc{"SceneShadowMode", {
        {"off", static_cast<std::int64_t>(SceneShadowMode::Off)},
        {"shadowmap", static_cast<std::int64_t>(SceneShadowMode::ShadowMap)},
        {"rt", static_cast<std::int64_t>(SceneShadowMode::RayTraced)},
    }};
    return desc;
}

// ============================================================================
// CameraComponent
// ============================================================================

nlohmann::json CameraComponent::SerializeSource() const
{
    auto data = Serialize(AgentDetailLevel::Full);
    data.erase("focal_length_mm");
    return data;
}

bool CameraComponent::Deserialize(const nlohmann::json& data, std::string& error)
{
    // Older snapshots also saved the derived lens. Its input range cannot
    // represent every valid FOV. Keep focal-only documents and live edits working.
    if (data.contains("fov_deg") && data.contains("focal_length_mm"))
    {
        auto source = data;
        source.erase("focal_length_mm");
        return SceneComponent::Deserialize(source, error);
    }
    return SceneComponent::Deserialize(data, error);
}

float CameraComponent::GetFocalLengthMm() const
{
    const float halfFov = std::clamp(GetFovRadians() * 0.5f, 0.005f, 1.45f);
    return kHalfSensorHeightMm / std::tan(halfFov);
}

void CameraComponent::SetFocalLengthMm(float mm)
{
    const float clamped = std::clamp(mm, 8.0f, 300.0f);
    const float fovRad = 2.0f * std::atan(kHalfSensorHeightMm / clamped);
    fovDeg_ = std::clamp(fovRad * kRadToDeg, 1.0f, 150.0f);
}

Vector3f CameraComponent::GetEye() const
{
    return owner_ ? owner_->WorldPosition() : Vector3f::ZERO;
}

Vector3f CameraComponent::GetForward() const
{
    return owner_ ? owner_->WorldForward() : Vector3f::UNIT_Y;
}

Vector3f CameraComponent::GetRight() const
{
    return owner_ ? owner_->WorldRight() : Vector3f::UNIT_X;
}

Vector3f CameraComponent::GetUp() const
{
    return owner_ ? owner_->WorldUp() : Vector3f::UNIT_Z;
}

Vector3f CameraComponent::GetForwardXY() const
{
    Vector3f f = GetForward();
    f.z = 0.0f;
    if (f.LengthSQ() < 1e-6f)
        return Vector3f(std::cos(orbitYaw_), std::sin(orbitYaw_), 0.0f);
    f.Normalize();
    return f;
}

Vector3f CameraComponent::GetRightXY() const
{
    Vector3f r = GetForwardXY().Cross(Vector3f::UNIT_Z);
    if (r.LengthSQ() < 1e-6f)
        return Vector3f::UNIT_X;
    r.Normalize();
    return r;
}

Matrix4f CameraComponent::GetViewMatrix() const
{
    const Vector3f eye = GetEye();
    const Vector3f forward = GetForward();
    const Vector3f target = (rigMode_ != CameraRigMode::Free)
        ? orbitTarget_
        : (eye + forward);

    Vector3f viewDir = SafeUnit(target - eye, forward);
    Vector3f upHint = Vector3f::UNIT_Z;
    if ((rigMode_ != CameraRigMode::Free && orbitRoll_ != 0.0f) || std::abs(viewDir.Dot(upHint)) > 0.995f)
        upHint = GetUp();
    return Matrix4f::LookAtRH(eye, eye + viewDir, upHint);
}

Matrix4f CameraComponent::GetProjectionMatrix(float aspect) const
{
    const float safeAspect = (std::max)(0.05f, aspect);
    const float zn = (std::max)(0.001f, nearPlane_);
    const float zf = (std::max)(zn + 0.01f, farPlane_);
    if (projection_ == CameraProjection::Orthographic)
        return Matrix4f::OrthoRH((std::max)(0.01f, orthoWidth_), (std::max)(0.01f, orthoHeight_), zn, zf);
    return Matrix4f::PerspectiveFovRH(GetFovRadians(), safeAspect, zn, zf);
}

Matrix4f CameraComponent::GetViewProjectionMatrix(float aspect) const
{
    Matrix4f vp;
    MatrixMultiply(vp, GetViewMatrix(), GetProjectionMatrix(aspect));
    return vp;
}

Matrix4f CameraComponent::GetClipToSkyMatrix(float aspect) const
{
    const Matrix4f view = GetViewMatrix();
    const Matrix4f proj = GetProjectionMatrix(aspect);
    return Matrix4f(
        view._11 / proj._11, view._21 / proj._11, view._31 / proj._11, 0.0f,
        view._12 / proj._22, view._22 / proj._22, view._32 / proj._22, 0.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        -view._13, -view._23, -view._33, 1.0f);
}

void CameraComponent::ClampRigAngles()
{
    const auto [loPitch, hiPitch] = (std::minmax)(minPitch_, maxPitch_);
    minPitch_ = loPitch;
    maxPitch_ = hiPitch;
    const auto [loDist, hiDist] = (std::minmax)(minDistance_, maxDistance_);
    minDistance_ = loDist;
    maxDistance_ = hiDist;
    orbitPitch_ = std::clamp(orbitPitch_, loPitch, hiPitch);
    orbitGoalPitch_ = std::clamp(orbitGoalPitch_, loPitch, hiPitch);
    orbitYaw_ = WrapAnglePi(orbitYaw_);
    orbitGoalYaw_ = WrapAnglePi(orbitGoalYaw_);
    orbitTargetDistance_ = std::clamp(orbitTargetDistance_, loDist, hiDist);
    orbitDistance_ = std::clamp(orbitDistance_, loDist, hiDist);
}

void CameraComponent::SyncNodeFromRig()
{
    if (!owner_)
        return;
    ClampRigAngles();
    const float cp = std::cos(orbitPitch_);
    const float sp = std::sin(orbitPitch_);
    // Look direction from eye to target: forward XY along (cos(yaw), sin(yaw)), pitch down when > 0.
    const Vector3f lookDir(cp * std::cos(orbitYaw_), cp * std::sin(orbitYaw_), -sp);
    Vector3f eye = orbitTarget_ - lookDir * orbitDistance_;
    if (eye.z < minEyeZ_)
        eye.z = minEyeZ_;
    resolvedOrbitDistance_ = orbitDistance_;

    Transform world = owner_->WorldTransform();
    Vector3f upHint = Vector3f::UNIT_Z;
    if (std::abs(lookDir.Dot(upHint)) > 0.995f)
        upHint = Vector3f(std::cos(orbitYaw_), std::sin(orbitYaw_), 0.0f);
    if (orbitRoll_ != 0.0f)
    {
        const auto forward = SafeUnit(orbitTarget_ - eye, lookDir);
        const auto right = SafeUnit(forward.Cross(upHint), Vector3f::UNIT_X);
        upHint = right.Cross(forward) * std::cos(orbitRoll_) + right * std::sin(orbitRoll_);
    }
    world.LookAt(eye, orbitTarget_, upHint);
    world.SetScale(Vector3f::ONE);
    owner_->SetWorldTransform(world);
}

void CameraComponent::SyncRigFromNode()
{
    if (!owner_)
        return;
    const Vector3f eye = owner_->WorldPosition();
    const Vector3f offset = orbitTarget_ - eye;
    const float dist = offset.Length();
    if (dist > 1e-4f)
    {
        const auto [loPitch, hiPitch] = (std::minmax)(minPitch_, maxPitch_);
        const auto [loDist, hiDist] = (std::minmax)(minDistance_, maxDistance_);
        orbitDistance_ = orbitTargetDistance_ = std::clamp(dist, loDist, hiDist);
        const Vector3f dir = offset / dist;
        orbitPitch_ = orbitGoalPitch_ = std::clamp(-std::asin(std::clamp(dir.z, -1.0f, 1.0f)), loPitch, hiPitch);
        orbitYaw_ = orbitGoalYaw_ = WrapAnglePi(std::atan2(dir.y, dir.x));
    }
}

void CameraComponent::StepRig(float dt)
{
    if (rigMode_ == CameraRigMode::Free)
        return;
    ClampRigAngles();
    if (smoothRate_ <= 0.0f || dt <= 0.0f)
    {
        orbitTarget_ = orbitGoalTarget_;
        orbitDistance_ = orbitTargetDistance_;
        orbitYaw_ = orbitGoalYaw_;
        orbitPitch_ = orbitGoalPitch_;
    }
    else
    {
        const float alpha = 1.0f - std::exp(-smoothRate_ * dt);
        orbitTarget_ += (orbitGoalTarget_ - orbitTarget_) * alpha;
        orbitDistance_ += (orbitTargetDistance_ - orbitDistance_) * alpha;
        const float dyaw = WrapAnglePi(orbitGoalYaw_ - orbitYaw_);
        orbitYaw_ = WrapAnglePi(orbitYaw_ + dyaw * alpha);
        orbitPitch_ += (orbitGoalPitch_ - orbitPitch_) * alpha;
    }
    SyncNodeFromRig();
}

void CameraComponent::AddOrbitDelta(float deltaYaw, float deltaPitch, bool immediate)
{
    const auto [loPitch, hiPitch] = (std::minmax)(minPitch_, maxPitch_);
    orbitGoalYaw_ = WrapAnglePi(orbitGoalYaw_ + deltaYaw);
    orbitGoalPitch_ = std::clamp(orbitGoalPitch_ + deltaPitch, loPitch, hiPitch);
    if (immediate)
    {
        orbitYaw_ = orbitGoalYaw_;
        orbitPitch_ = orbitGoalPitch_;
        SyncNodeFromRig();
    }
}

void CameraComponent::AddZoomDelta(float wheelSteps, bool immediate)
{
    const auto [loDist, hiDist] = (std::minmax)(minDistance_, maxDistance_);
    orbitTargetDistance_ = std::clamp(orbitTargetDistance_ * std::exp(-0.14f * wheelSteps),
        loDist, hiDist);
    if (immediate)
    {
        orbitDistance_ = orbitTargetDistance_;
        SyncNodeFromRig();
    }
}

void CameraComponent::PanOrbit(float deltaScreenX, float deltaScreenY, float viewportWidth, float viewportHeight)
{
    if (viewportHeight <= 0.0f || viewportWidth <= 0.0f)
        return;
    const float unitsPerPixel = 2.0f * orbitDistance_ * std::tan(GetFovRadians() * 0.5f) / viewportHeight;
    const Vector3f delta = (GetUp() * deltaScreenY - GetRight() * deltaScreenX) * unitsPerPixel;
    orbitTarget_ += delta;
    orbitGoalTarget_ = orbitTarget_;
    SyncNodeFromRig();
}

bool CameraComponent::AlignAxis(std::string_view axis)
{
    if (axis == "front")
    {
        orbitYaw_ = orbitGoalYaw_ = Mathf::HALF_PI;
        orbitPitch_ = orbitGoalPitch_ = 0.0f;
    }
    else if (axis == "back")
    {
        orbitYaw_ = orbitGoalYaw_ = -Mathf::HALF_PI;
        orbitPitch_ = orbitGoalPitch_ = 0.0f;
    }
    else if (axis == "top")
    {
        const auto [loPitch, hiPitch] = (std::minmax)(minPitch_, maxPitch_);
        orbitYaw_ = orbitGoalYaw_ = Mathf::HALF_PI;
        orbitPitch_ = orbitGoalPitch_ = std::clamp(Mathf::HALF_PI - 0.001f, loPitch, hiPitch);
    }
    else if (axis == "bottom")
    {
        const auto [loPitch, hiPitch] = (std::minmax)(minPitch_, maxPitch_);
        orbitYaw_ = orbitGoalYaw_ = Mathf::HALF_PI;
        orbitPitch_ = orbitGoalPitch_ = std::clamp(-Mathf::HALF_PI + 0.001f, loPitch, hiPitch);
    }
    else if (axis == "left")
    {
        orbitYaw_ = orbitGoalYaw_ = 0.0f;
        orbitPitch_ = orbitGoalPitch_ = 0.0f;
    }
    else if (axis == "right")
    {
        orbitYaw_ = orbitGoalYaw_ = Mathf::PI;
        orbitPitch_ = orbitGoalPitch_ = 0.0f;
    }
    else
    {
        return false;
    }
    if (rigMode_ == CameraRigMode::Free)
        rigMode_ = CameraRigMode::Orbit;
    SyncNodeFromRig();
    return true;
}

void CameraComponent::FitBounds(const AABB& bounds, float aspect)
{
    if (bounds.vMin.x > bounds.vMax.x || bounds.vMin.y > bounds.vMax.y || bounds.vMin.z > bounds.vMax.z)
        return;
    const Vector3f center = (bounds.vMin + bounds.vMax) * 0.5f;
    const Vector3f extent = (bounds.vMax - bounds.vMin) * 0.5f;
    const float radius = (std::max)(0.05f, extent.Length());
    const float vFov = GetFovRadians();
    const float halfMinFov = (std::min)(vFov * 0.5f, std::atan(std::tan(vFov * 0.5f) * (std::max)(0.1f, aspect)));
    const auto [loDist, hiDist] = (std::minmax)(minDistance_, maxDistance_);
    const float dist = std::clamp(1.15f * radius / (std::max)(0.05f, std::sin(halfMinFov)),
        loDist, hiDist);

    orbitTarget_ = orbitGoalTarget_ = center;
    orbitDistance_ = orbitTargetDistance_ = std::clamp(dist, 0.01f, 5000.0f);
    if (autoClipPlanes_)
    {
        nearPlane_ = std::clamp(dist - radius * 2.5f, 0.005f, 100.0f);
        farPlane_ = std::clamp((std::max)(nearPlane_ + 10.0f, dist + radius * 4.0f), 1.0f, 100000.0f);
    }
    SyncNodeFromRig();
}

const TypeDesc& CameraComponent::StaticTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<CameraComponent>("Camera", "3D camera (right-handed Z-up)")
        .Field("enabled", &CameraComponent::enabled_).Summary().Default(true)
        .Field("is_primary", &CameraComponent::isPrimary_).Summary().Default(true)
        .EnumField("projection", &CameraComponent::projection_, &GetCameraProjectionEnum())
            .Summary().Default(CameraProjection::Perspective)
        .Field("fov_deg", &CameraComponent::fovDeg_).Summary().Range(1.0, 150.0).Unit("degrees").Default(60.0f)
        .Property<float>("focal_length_mm",
            [](const CameraComponent& c) { return c.GetFocalLengthMm(); },
            [](CameraComponent& c, const float& mm, std::string&) { c.SetFocalLengthMm(mm); return true; })
            .Range(1.0, 500.0).Unit("mm").Help("Equivalent 36mm full-frame focal length")
        .Field("near_plane", &CameraComponent::nearPlane_).Range(0.001, 100.0).Unit("meters").Default(0.05f)
        .Field("far_plane", &CameraComponent::farPlane_).Range(1.0, 100000.0).Unit("meters").Default(1000.0f)
        .Field("ortho_width", &CameraComponent::orthoWidth_).Range(0.01, 10000.0).Unit("meters").Default(10.0f)
        .Field("ortho_height", &CameraComponent::orthoHeight_).Range(0.01, 10000.0).Unit("meters").Default(10.0f)
        .Field("auto_clip_planes", &CameraComponent::autoClipPlanes_).Default(false)
        .Field("clear_color", &CameraComponent::clearColor_).AsColor().Min(0.0).Default(Vector4f(0.07f, 0.09f, 0.12f, 1.0f))
        .EnumField("rig_mode", &CameraComponent::rigMode_, &GetCameraRigModeEnum())
            .Summary().Default(CameraRigMode::Free)
            .OnChanged([](CameraComponent& c) { if (c.rigMode_ != CameraRigMode::Free) c.SyncNodeFromRig(); })
        .Field("orbit_target", &CameraComponent::orbitTarget_).Summary().Unit("meters")
            .OnChanged([](CameraComponent& c) { c.orbitGoalTarget_ = c.orbitTarget_; if (c.rigMode_ != CameraRigMode::Free) c.SyncNodeFromRig(); })
        .Field("orbit_distance", &CameraComponent::orbitDistance_).Summary().Range(0.01, 5000.0).Unit("meters")
            .OnChanged([](CameraComponent& c) { c.orbitTargetDistance_ = c.orbitDistance_; if (c.rigMode_ != CameraRigMode::Free) c.SyncNodeFromRig(); })
        .Field("orbit_yaw", &CameraComponent::orbitYaw_).Summary().Unit("radians")
            .OnChanged([](CameraComponent& c) { c.orbitGoalYaw_ = c.orbitYaw_; if (c.rigMode_ != CameraRigMode::Free) c.SyncNodeFromRig(); })
        .Field("orbit_pitch", &CameraComponent::orbitPitch_).Summary().Unit("radians")
            .OnChanged([](CameraComponent& c) { c.orbitGoalPitch_ = c.orbitPitch_; if (c.rigMode_ != CameraRigMode::Free) c.SyncNodeFromRig(); })
        .Field("orbit_roll", &CameraComponent::orbitRoll_).Unit("radians").Default(0.0f)
            .OnChanged([](CameraComponent& c) { if (c.rigMode_ != CameraRigMode::Free) c.SyncNodeFromRig(); })
        .Field("min_pitch", &CameraComponent::minPitch_).Range(-1.57, 1.57).Unit("radians").Default(-1.55f)
            .OnChanged([](CameraComponent& c) { if (c.minPitch_ > c.maxPitch_) c.maxPitch_ = c.minPitch_; c.ClampRigAngles(); })
        .Field("max_pitch", &CameraComponent::maxPitch_).Range(-1.57, 1.57).Unit("radians").Default(1.55f)
            .OnChanged([](CameraComponent& c) { if (c.maxPitch_ < c.minPitch_) c.minPitch_ = c.maxPitch_; c.ClampRigAngles(); })
        .Field("min_distance", &CameraComponent::minDistance_).Range(0.01, 100.0).Unit("meters").Default(0.05f)
            .OnChanged([](CameraComponent& c) { if (c.minDistance_ > c.maxDistance_) c.maxDistance_ = c.minDistance_; c.ClampRigAngles(); })
        .Field("max_distance", &CameraComponent::maxDistance_).Range(0.1, 10000.0).Unit("meters").Default(250.0f)
            .OnChanged([](CameraComponent& c) { if (c.maxDistance_ < c.minDistance_) c.minDistance_ = c.maxDistance_; c.ClampRigAngles(); })
        .Field("min_eye_z", &CameraComponent::minEyeZ_).Unit("meters").Default(-1000.0f)
        .Field("smooth_rate", &CameraComponent::smoothRate_).Range(0.0, 60.0).Default(0.0f)
        .Field("collision_enabled", &CameraComponent::collisionEnabled_).Default(true)
        .Field("collision_probe_radius", &CameraComponent::collisionProbeRadius_).Range(0.04, 1.0).Unit("meters").Default(0.22f)
        .Field("collision_min_distance", &CameraComponent::collisionMinDistance_).Range(0.1, 20.0).Unit("meters").Default(0.65f)
        .Field("collision_recover_rate", &CameraComponent::collisionRecoverRate_).Range(0.0, 60.0).Default(10.0f)
        .Field("terrain_clearance", &CameraComponent::terrainClearance_).Range(0.0, 5.0).Unit("meters").Default(0.25f)
        .Field("resolved_orbit_distance", &CameraComponent::resolvedOrbitDistance_).ReadOnly().Unit("meters")
        .Action("look_at", "Point camera at a world-space target position.",
            R"({"properties":{"target":{"type":"array"}},"required":["target"],"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](CameraComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                Vector3f target;
                if (!args.contains("target") || !ReflectionDetail::ParseVec3(args["target"], target, std::nullopt, std::nullopt, err))
                {
                    ok = false;
                    return nlohmann::json::object();
                }
                c.orbitTarget_ = c.orbitGoalTarget_ = target;
                if (c.Owner())
                {
                    c.Owner()->LookAt(target, Vector3f::UNIT_Z);
                    c.SyncRigFromNode();
                }
                ok = true;
                return c.Serialize(AgentDetailLevel::Summary);
            })
        .Action("align_view", "Align orbit camera to front/back/top/bottom/left/right axis.",
            R"({
                "properties":{"axis":{"enum":["front","back","top","bottom","left","right"],"type":"string"}},
                "required":["axis"],
                "type":"object"
            })"_schema,
            AgentPermission::RuntimeMutate,
            [](CameraComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                if (!args.contains("axis") || !args["axis"].is_string() || !c.AlignAxis(args["axis"].get_ref<const std::string&>()))
                {
                    ok = false;
                    err = "Expected axis front|back|top|bottom|left|right.";
                    return nlohmann::json::object();
                }
                ok = true;
                return c.Serialize(AgentDetailLevel::Summary);
            })
        .Action("fit_bounds", "Fit camera distance and target to scene bounds.",
            R"({"properties":{"aspect":{"type":"number"}},"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](CameraComponent& c, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                Scene* scene = c.OwnerScene();
                if (!scene)
                {
                    ok = false;
                    err = "Camera is not attached to a scene.";
                    return nlohmann::json::object();
                }
                const float aspect = args.value("aspect", 16.0f / 9.0f);
                const AABB bounds = scene->ComputeSceneBounds(true);
                c.FitBounds(bounds, aspect);
                ok = true;
                return c.Serialize(AgentDetailLevel::Summary);
            })
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> CameraComponent::Clone() const
{
    return std::make_unique<CameraComponent>(*this);
}

// ============================================================================
// LightComponent
// ============================================================================

Vector3f LightComponent::DirectionToLight() const
{
    if (!owner_)
        return SafeUnit({0.45f, -0.55f, 0.70f}, Vector3f::UNIT_Z);
    return SafeUnit(-owner_->WorldForward(), Vector3f::UNIT_Z);
}

bool LightComponent::SetDirectionToLight(const Vector3f& dir, std::string& error)
{
    if (dir.LengthSQ() < 1e-8f || !std::isfinite(dir.x) || !std::isfinite(dir.y) || !std::isfinite(dir.z))
    {
        error = "direction_to_light must be a non-zero finite vector.";
        return false;
    }
    if (!owner_)
    {
        error = "Light component is not attached to a node.";
        return false;
    }
    const Vector3f lightEmitDir = -SafeUnit(dir, Vector3f::UNIT_Z);
    // Loading a serialized light can replay its derived direction after the
    // transform. Rebuilding a matching orientation with world up loses Box roll.
    if ((lightEmitDir + DirectionToLight()).LengthSQ() < 1e-12f) return true;
    owner_->LookAt(owner_->WorldPosition() + lightEmitDir, Vector3f::UNIT_Z);
    return true;
}

AnalyticLight LightComponent::ToAnalyticLight() const
{
    AnalyticLight light;
    light.type = lightType_;
    light.position = owner_ ? owner_->WorldPosition() : Vector3f::ZERO;
    light.directionToLight = DirectionToLight();
    light.right = owner_ ? SafeUnit(owner_->WorldRight(), Vector3f::UNIT_X) : Vector3f::UNIT_X;
    light.boxWidth = (std::max)(0.001f, boxWidth_);
    light.boxHeight = (std::max)(0.001f, boxHeight_);
    light.lightMask = lightMask_;
    light.shadowMask = shadowMask_;
    light.shadowBias = shadowBias_;
    light.shadowNormalBias = shadowNormalBias_;
    light.color = color_;
    light.intensity = enabled_ ? intensity_ : 0.0f;
    light.radius = (std::max)(0.01f, sourceRadius_);
    light.range = (std::max)(0.05f, range_);
    const float innerRad = std::clamp(innerConeDeg_, 0.0f, 89.0f) * kDegToRad;
    const float outerRad = std::clamp((std::max)(outerConeDeg_, innerConeDeg_ + 0.1f), 0.1f, 89.9f) * kDegToRad;
    light.innerCos = std::cos(innerRad);
    light.outerCos = std::cos(outerRad);
    return light;
}

const TypeDesc& LightComponent::StaticTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<LightComponent>("Light", "Analytic light source (directional, point, spot, or box)")
        .Field("enabled", &LightComponent::enabled_).Summary().Default(true)
        .EnumField("light_type", &LightComponent::lightType_, &GetLightTypeEnum())
            .Summary().Default(LightType::Directional)
        .Field("color", &LightComponent::color_).Summary().AsColor().Min(0.0).Default(Vector3f::ONE)
        .Field("intensity", &LightComponent::intensity_).Summary().Range(0.0, 1000.0).Default(2.5f)
        .Field("range", &LightComponent::range_).Range(0.05, 10000.0).Unit("meters").Default(15.0f)
        .Field("box_width", &LightComponent::boxWidth_).Range(0.001, 10000.0).Unit("meters").Default(1.0f)
        .Field("box_height", &LightComponent::boxHeight_).Range(0.001, 10000.0).Unit("meters").Default(1.0f)
        .Field("light_mask", &LightComponent::lightMask_).Range(0,65535).Default(65535u)
        .Field("shadow_mask", &LightComponent::shadowMask_).Range(0,65535).Default(65535u)
        .Field("source_radius", &LightComponent::sourceRadius_).Range(0.01, 5.0).Unit("meters").Default(0.12f)
        .Field("inner_cone_deg", &LightComponent::innerConeDeg_).Range(0.0, 89.0).Unit("degrees").Default(25.0f)
        .Field("outer_cone_deg", &LightComponent::outerConeDeg_).Range(0.1, 89.9).Unit("degrees").Default(40.0f)
        .Field("cast_shadows", &LightComponent::castShadows_).Summary().Default(false)
        .Field("shadow_bias", &LightComponent::shadowBias_).Range(0.0, 0.05).Default(0.00025f)
        .Field("shadow_normal_bias", &LightComponent::shadowNormalBias_).Range(0.0, 10.0).Default(1.5f)
        .Field("shadow_bounds_radius", &LightComponent::shadowBoundsRadius_).Range(0.5, 500.0).Unit("meters").Default(4.5f)
        .Field("shadow_focus_distance", &LightComponent::shadowFocusDistance_).Range(0.0, 10000.0).Unit("meters").Default(0.0f)
        .Field("shadow_texel_snapping", &LightComponent::shadowTexelSnapping_).Default(true)
        .Field("priority", &LightComponent::priority_).Range(-100.0, 100.0).Default(0)
        .Property<Vector3f>("direction_to_light",
            [](const LightComponent& l) { return l.DirectionToLight(); },
            [](LightComponent& l, const Vector3f& d, std::string& err) { return l.SetDirectionToLight(d, err); })
            .Validate([](const FieldDesc&, const nlohmann::json& val, std::string& err) {
                Vector3f d;
                if (!ReflectionDetail::ParseVec3(val, d, std::nullopt, std::nullopt, err))
                    return false;
                if (d.LengthSQ() < 1e-8f || !std::isfinite(d.x) || !std::isfinite(d.y) || !std::isfinite(d.z))
                {
                    err = "direction_to_light must be a non-zero finite vector.";
                    return false;
                }
                return true;
            })
            .Summary().Help("Unit vector pointing from surface toward the light source")
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> LightComponent::Clone() const
{
    return std::make_unique<LightComponent>(*this);
}

// ============================================================================
// ModelComponent
// ============================================================================

void ModelComponent::MarkGeometryDirty()
{
    geometryDirty_ = true;
    ++geometryRevision_;
    if (Scene* scene = OwnerScene())
    {
        if (Owner())
            scene->MarkSpatialDirty(Owner()->Id());
    }
}

void ModelComponent::SetStats(const AABB& bounds, std::uint64_t verts, std::uint64_t tris,
    std::uint64_t subMeshes, std::uint64_t mats, bool skinned)
{
    localBounds_ = bounds;
    vertexCount_ = verts;
    triangleCount_ = tris;
    subMeshCount_ = subMeshes;
    materialCount_ = mats;
    hasSkeleton_ = skinned;
    geometryDirty_ = false;
    if (Scene* scene = OwnerScene())
    {
        if (Owner())
            scene->MarkSpatialDirty(Owner()->Id());
    }
}

const TypeDesc& ModelComponent::StaticTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<ModelComponent>("Model", "3D mesh, primitive, or external asset reference")
        .Field("enabled", &ModelComponent::enabled_).Summary().Default(true)
        .Field("visible", &ModelComponent::visible_).Summary().Default(true)
        .EnumField("source", &ModelComponent::source_, &GetModelSourceEnum())
            .Summary().Default(ModelSource::Empty)
            .OnChanged([](ModelComponent& m) { m.MarkGeometryDirty(); })
        .EnumField("primitive_kind", &ModelComponent::primitiveKind_, &GetPrimitiveKindEnum())
            .Default(PrimitiveKind::Box)
            .OnChanged([](ModelComponent& m) { m.MarkGeometryDirty(); })
        .Field("primitive_size", &ModelComponent::primitiveSize_).Min(0.001).Unit("meters").Default(Vector3f::ONE)
            .OnChanged([](ModelComponent& m) { m.MarkGeometryDirty(); })
        .Field("primitive_segments", &ModelComponent::primitiveSegments_).Range(3.0, 128.0).Default(24u)
            .OnChanged([](ModelComponent& m) { m.MarkGeometryDirty(); })
        .Field("asset_path", &ModelComponent::assetPath_).AsPath().Summary()
            .OnChanged([](ModelComponent& m) { m.MarkGeometryDirty(); })
        .Field("external_key", &ModelComponent::externalKey_)
        .Field("procedural_asset", &ModelComponent::proceduralAsset_).Summary()
            .OnChanged([](ModelComponent& m) { m.MarkGeometryDirty(); })
        .JsonProperty("procedural_params",
            [](const ModelComponent& m, AgentDetailLevel) -> nlohmann::json { return m.proceduralParams_; },
            [](ModelComponent& m, const nlohmann::json& v, std::string& err) -> bool {
                if (!v.is_object() && !v.is_null()) { err = "procedural_params must be a JSON object."; return false; }
                m.proceduralParams_ = v.is_null() ? nlohmann::json::object() : v;
                m.MarkGeometryDirty();
                return true;
            },
            [](const nlohmann::json& v, std::string& err) -> bool {
                if (!v.is_object() && !v.is_null()) { err = "procedural_params must be a JSON object."; return false; }
                return true;
            })
        .Field("procedural_material", &ModelComponent::proceduralMaterial_)
        .JsonProperty("procedural_material_overrides",
            [](const ModelComponent& m, AgentDetailLevel) -> nlohmann::json { return m.proceduralMaterialOverrides_; },
            [](ModelComponent& m, const nlohmann::json& v, std::string& err) -> bool {
                if (!v.is_object() && !v.is_null()) { err = "procedural_material_overrides must be a JSON object."; return false; }
                m.proceduralMaterialOverrides_ = v.is_null() ? nlohmann::json::object() : v;
                return true;
            },
            [](const nlohmann::json& v, std::string& err) -> bool {
                if (!v.is_object() && !v.is_null()) { err = "procedural_material_overrides must be a JSON object."; return false; }
                return true;
            })
        .Field("light_mask", &ModelComponent::lightMask_).Range(0,65535).Default(65535u)
        .Field("shadow_mask", &ModelComponent::shadowMask_).Range(0,65535).Default(65535u)
        .Field("cast_shadow", &ModelComponent::castShadow_).Default(true)
        .Field("receive_shadow", &ModelComponent::receiveShadow_).Default(true)
        .EnumField("surface_mode", &ModelComponent::surfaceMode_, &GetModelSurfaceModeEnum())
            .Summary().Default(ModelSurfaceMode::Material)
        .EnumField("wireframe", &ModelComponent::wireframeMode_, &GetModelWireframeModeEnum())
            .Summary().Default(ModelWireframeMode::Off)
        .Field("override_material", &ModelComponent::overrideMaterial_).Default(false)
        .Field("base_color", &ModelComponent::baseColor_).AsColor().Range(0.0, 1.0).Default(Vector4f(0.8f, 0.8f, 0.8f, 1.0f))
        .Field("metallic", &ModelComponent::metallic_).Range(0.0, 1.0).Default(0.0f)
        .Field("roughness", &ModelComponent::roughness_).Range(0.04, 1.0).Default(0.5f)
        .Field("planar_receiver", &ModelComponent::planarReceiver_).Default(false)
        .Field("ssr_receiver", &ModelComponent::ssrReceiver_).Default(false)
        .Field("reflection_visible", &ModelComponent::reflectionVisible_).Default(true)
        .Field("emissive", &ModelComponent::emissive_).AsColor().Min(0.0).Default(Vector3f::ZERO)
        .Field("forced_lod", &ModelComponent::forcedLod_).Range(-1.0, 7.0).Default(-1)
        .Field("local_bounds", &ModelComponent::localBounds_).ReadOnly()
        .Field("vertex_count", &ModelComponent::vertexCount_).ReadOnly()
        .Field("triangle_count", &ModelComponent::triangleCount_).ReadOnly()
        .Field("submesh_count", &ModelComponent::subMeshCount_).ReadOnly()
        .Field("material_count", &ModelComponent::materialCount_).ReadOnly()
        .Field("lod_count", &ModelComponent::lodCount_).ReadOnly()
        .Field("active_lod", &ModelComponent::activeLod_).ReadOnly()
        .Field("has_skeleton", &ModelComponent::hasSkeleton_).ReadOnly()
        .Action("load_asset", "Load a 3D asset file onto this model component.",
            R"({"properties":{"path":{"type":"string"}},"required":["path"],"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](ModelComponent& m, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                if (!args.contains("path") || !args["path"].is_string())
                {
                    ok = false;
                    err = "Expected string 'path'.";
                    return nlohmann::json::object();
                }
                const std::string path = args["path"].get<std::string>();
                if (m.onLoadAsset)
                {
                    ok = m.onLoadAsset(m, path, err);
                }
                else
                {
                    const bool isCatalog = path.rfind("asset://", 0) == 0 ||
                        (path.size() >= 10 && path.substr(path.size() - 10) == "asset.json");
                    m.source_ = isCatalog ? ModelSource::CatalogAsset : ModelSource::GltfStatic;
                    m.assetPath_ = path;
                    m.MarkGeometryDirty();
                    ok = true;
                }
                return m.Serialize(AgentDetailLevel::Summary);
            })
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> ModelComponent::Clone() const
{
    auto copy = std::make_unique<ModelComponent>(*this);
    copy->onLoadAsset = {};
    copy->MarkGeometryDirty();
    return copy;
}

// ============================================================================
// EnvironmentComponent
// ============================================================================

namespace
{
bool CheckCloudLayer(const EnvironmentComponent& env, std::string& error)
{
    const auto& layer = env.clouds_;
    // The reference point must be below the shell. Treat a partial edit as
    // a change to the existing settings, including during scene.batch dry runs.
    if (layer.enabled && env.mode_ == SceneEnvironmentMode::PhysicalSky &&
        !(env.atmosphere_.lightingAltitudeM < layer.baseAltitudeM &&
          layer.baseAltitudeM < layer.topAltitudeM && layer.topAltitudeM < 100000.0f))
    {
        error = "Expected lighting_altitude_m < base_altitude_m < top_altitude_m < 100000.";
        return false;
    }
    return true;
}
}

bool EnvironmentComponent::Deserialize(const nlohmann::json& data, std::string& error)
{
    EnvironmentComponent candidate(*this);
    if (!candidate.SceneComponent::Deserialize(data, error) || !CheckCloudLayer(candidate, error))
        return false;
    return SceneComponent::Deserialize(data, error);
}

bool EnvironmentComponent::ApplyPatch(const nlohmann::json& patch, bool dryRun, std::string& error)
{
    EnvironmentComponent candidate(*this);
    if (!candidate.SceneComponent::ApplyPatch(patch, false, error) || !CheckCloudLayer(candidate, error))
        return false;
    return dryRun || SceneComponent::ApplyPatch(patch, false, error);
}

bool EnvironmentComponent::ConsumeEnvironmentDirty()
{
    const bool wasDirty = environmentDirty_;
    environmentDirty_ = false;
    return wasDirty;
}

const TypeDesc& EnvironmentComponent::StaticTypeDesc()
{
    static const TypeDesc atmosphere = TypeBuilder<PhysicalAtmosphereSettings>("PhysicalAtmosphere")
        .Field("sea_level_m", &PhysicalAtmosphereSettings::seaLevelM).Unit("meters").Default(0.0f)
        .Field("lighting_altitude_m", &PhysicalAtmosphereSettings::lightingAltitudeM)
            .Range(0.0, 99999.0).Unit("meters").Default(0.0f)
        .Field("aerosol_scale", &PhysicalAtmosphereSettings::aerosolScale).Range(0.0, 20.0).Default(1.0f)
        .Field("ground_albedo", &PhysicalAtmosphereSettings::groundAlbedo).AsColor().Range(0.0, 1.0)
        .Build();
    static const TypeDesc clouds = TypeBuilder<CloudSettings>("CloudSettings")
        .Field("enabled", &CloudSettings::enabled).Default(false)
        .Field("seed", &CloudSettings::seed).Default(17u)
        .Field("coverage", &CloudSettings::coverage).Range(0.0, 1.0).Default(0.55f)
        .Field("base_altitude_m", &CloudSettings::baseAltitudeM).Unit("meters").Range(1.0, 99998.0).Default(1500.0f)
        .Field("top_altitude_m", &CloudSettings::topAltitudeM).Unit("meters").Range(2.0, 99999.0).Default(2500.0f)
        .Field("extinction_per_m", &CloudSettings::extinctionPerM).Range(0.0, 100.0).Default(0.008f)
        .Build();
    static const TypeDesc desc = TypeBuilder<EnvironmentComponent>("Environment", "Sky, IBL, fog, and ground settings")
        .Field("enabled", &EnvironmentComponent::enabled_).Summary().Default(true)
        .EnumField("mode", &EnvironmentComponent::mode_, &GetSceneEnvironmentModeEnum())
            .Summary().Default(SceneEnvironmentMode::Studio)
            .OnChanged([](EnvironmentComponent& e) { e.MarkEnvironmentDirty(); })
        .Field("sun_node", &EnvironmentComponent::sunNode_)
        .StructField("atmosphere", &EnvironmentComponent::atmosphere_, &atmosphere)
        .StructField("clouds", &EnvironmentComponent::clouds_, &clouds)
        .Field("hdr_path", &EnvironmentComponent::hdrPath_).AsPath()
            .OnChanged([](EnvironmentComponent& e) { e.MarkEnvironmentDirty(); })
        .Field("diffuse_hdr_path", &EnvironmentComponent::diffuseHdrPath_).AsPath()
            .OnChanged([](EnvironmentComponent& e) { e.MarkEnvironmentDirty(); })
        .Field("diffuse_gain", &EnvironmentComponent::diffuseGain_).Range(0, 100).Default(1.0f)
            .OnChanged([](EnvironmentComponent& e) { e.MarkEnvironmentDirty(); })
        .Field("radiance_gain", &EnvironmentComponent::radianceGain_).Range(0, 100).Default(1.0f)
            .OnChanged([](EnvironmentComponent& e) { e.MarkEnvironmentDirty(); })
        .Field("show_sky", &EnvironmentComponent::showSky_).Summary().Default(true)
        .StructField("settings", &EnvironmentComponent::settings_, &GetEnvironmentSettingsTypeDesc())
            .OnChanged([](EnvironmentComponent& e) { e.MarkEnvironmentDirty(); })
        .StructField("fog", &EnvironmentComponent::fog_, &GetFogSettingsTypeDesc())
        .Field("infinite_ground_enabled", &EnvironmentComponent::infiniteGroundEnabled_).Summary().Default(false)
        .StructField("ground", &EnvironmentComponent::ground_, &GetInfiniteGroundSettingsTypeDesc())
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> EnvironmentComponent::Clone() const
{
    auto copy = std::make_unique<EnvironmentComponent>(*this);
    copy->MarkEnvironmentDirty();
    return copy;
}

// ============================================================================
// OceanComponent
// ============================================================================

const TypeDesc& OceanComponent::StaticTypeDesc()
{
    // Validate the gap between the preset sentinel and the first physical
    // value during archive loading, scene.set and scene.batch dry runs alike.
    auto overrideRange = [](float low, float inherit = 0.f) {
        return [=](const FieldDesc& field, const nlohmann::json& value, std::string& error) {
            float v;
            if (!ReflectionDetail::FieldTraits<float>::FromJson(value, v, field.minValue, field.maxValue, error))
                return false;
            if (v == inherit || v >= low)
                return true;
            error = field.help;
            return false;
        };
    };
    static const TypeDesc desc = TypeBuilder<OceanComponent>("Ocean", "Open ocean at the atmospheric sea level")
        .Field("enabled", &OceanComponent::enabled_).Summary().Default(true)
        .Field("seed", &OceanComponent::seed_).Summary().Default(431u)
        .Field("preset", &OceanComponent::preset_).Summary().Range(0, 3).Default(2)
            .Help("0 light breeze, 1 long swell, 2 crossing seas, 3 strong wind.")
        .Field("direction_deg", &OceanComponent::directionDeg_).Summary().Range(-360, 360).Unit("degrees").Default(0.f)
            .Help("Wind wave propagation from +Y toward +X.")
        .Field("amplitude", &OceanComponent::amplitude_).Summary().Range(0, 4).Default(1.f)
        .Field("choppiness", &OceanComponent::choppiness_).Range(0, 2).Default(1.f)
        .Field("foam", &OceanComponent::foam_).Range(0, 4).Default(1.f)
        .Field("detail", &OceanComponent::detail_).Range(0, 4).Default(1.f)
        .Field("performance", &OceanComponent::performance_).Summary().Range(-1, 1).Default(-1)
            .Help("-1 platform default, 0 full, 1 performance.")
        .Field("wind_hs_m", &OceanComponent::windHs_).Range(0, 12).Unit("meters").Default(0.f)
            .Help("Wind wave significant height, 0 inherits the preset.")
        .Field("wind_tp_s", &OceanComponent::windTp_).Range(0, 20).Unit("seconds").Default(0.f)
            .Help("Wind wave peak period in [2,20], or 0 for the preset.").Validate(overrideRange(2))
        .Field("wind_spread_deg", &OceanComponent::windSpread_).Range(0, 90).Unit("degrees").Default(0.f)
            .Help("Wind wave directional half-width in [8,90], or 0 for the preset.").Validate(overrideRange(8))
        .Field("wind_gamma", &OceanComponent::windGamma_).Range(0, 10).Default(0.f)
            .Help("Wind wave peak enhancement in [1,10], or 0 for the preset.").Validate(overrideRange(1))
        .Field("swell_hs_m", &OceanComponent::swellHs_).Range(0, 12).Unit("meters").Default(0.f)
            .Help("Swell significant height, 0 inherits the preset.")
        .Field("swell_tp_s", &OceanComponent::swellTp_).Range(0, 20).Unit("seconds").Default(0.f)
            .Help("Swell peak period in [2,20], or 0 for the preset.").Validate(overrideRange(2))
        .Field("swell_spread_deg", &OceanComponent::swellSpread_).Range(0, 90).Unit("degrees").Default(0.f)
            .Help("Swell directional half-width in [8,90], or 0 for the preset.").Validate(overrideRange(8))
        .Field("swell_gamma", &OceanComponent::swellGamma_).Range(0, 10).Default(0.f)
            .Help("Swell peak enhancement in [1,10], or 0 for the preset.").Validate(overrideRange(1))
        .Field("swell_angle_deg", &OceanComponent::swellAngleDeg_).Range(-360, 180).Unit("degrees").Default(-360.f)
            .Help("Angle relative to wind waves in [-180,180], or -360 for the preset.").Validate(overrideRange(-180, -360))
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> OceanComponent::Clone() const
{
    return std::make_unique<OceanComponent>(*this);
}

// ============================================================================
// PostProcessComponent
// ============================================================================

const TypeDesc& PostProcessComponent::StaticTypeDesc()
{
    static const TypeDesc csm = TypeBuilder<CsmSettings>("CsmSettings")
        .Field("enabled", &CsmSettings::enabled).Default(false)
        .Field("distance_m", &CsmSettings::distanceM).Range(1.0, 100000.0).Unit("meters").Default(300.0f)
        .Build();
    static const TypeDesc forwardPlus = TypeBuilder<ForwardPlusSettings>("ForwardPlusSettings")
        .Field("enabled", &ForwardPlusSettings::enabled).Default(false)
        .Build();
    static const TypeDesc reflections = TypeBuilder<ReflectionSettings>("ReflectionSettings")
        .Field("planar", &ReflectionSettings::planar).Default(false)
        .Field("ssr", &ReflectionSettings::ssr).Default(false).Help("Desktop only, current opaque frame.")
        .Field("plane_height", &ReflectionSettings::planeHeight).Unit("meters").Default(0.f)
        .Field("scale", &ReflectionSettings::scale).Range(.125,1).Default(.5f)
        .Field("mobile_scale", &ReflectionSettings::mobileScale).Range(.125,.5).Default(.25f)
        .Field("filter_strength", &ReflectionSettings::filterStrength).Range(0,3).Default(1.f)
        .Field("ssr_distance", &ReflectionSettings::ssrDistance).Range(.1,500).Unit("meters").Default(30.f)
        .Field("ssr_thickness", &ReflectionSettings::ssrThickness).Range(.001,1).Unit("meters").Default(.08f)
        .Build();
    static const TypeDesc desc = TypeBuilder<PostProcessComponent>("PostProcess", "Exposure, tone mapping, bloom, AA, and ray tracing")
        .Field("enabled", &PostProcessComponent::enabled_).Summary().Default(true)
        .Field("exposure_ev", &PostProcessComponent::exposureEv_).Summary().Range(-8.0, 8.0).Unit("ev").Default(0.0f)
        .Field("fxaa_enabled", &PostProcessComponent::fxaaEnabled_).Summary().Default(true)
        .StructField("bloom", &PostProcessComponent::bloom_, &GetBloomSettingsTypeDesc())
        .EnumField("visualization_mode", &PostProcessComponent::visualizationMode_, &GetRenderVisualizationModeEnum())
            .Summary().Default(RenderVisualizationMode::Lit)
        .Field("local_shadow_size", &PostProcessComponent::localShadowSize_).Range(0,2048).Default(0u)
            .Help("Forward+ Box and Spot tile resolution. Zero disables local shadows.")
        .EnumField("shadow_mode", &PostProcessComponent::shadowMode_, &GetSceneShadowModeEnum())
            .Summary().Default(SceneShadowMode::ShadowMap)
        .StructField("csm", &PostProcessComponent::csm_, &csm)
        .StructField("forward_plus", &PostProcessComponent::forwardPlus_, &forwardPlus)
        .StructField("reflections", &PostProcessComponent::reflections_, &reflections)
        .StructField("rtao", &PostProcessComponent::rtao_, &GetRtaoSettingsTypeDesc())
        .StructField("rt_shadow", &PostProcessComponent::rtShadow_, &GetRtShadowSettingsTypeDesc())
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> PostProcessComponent::Clone() const
{
    return std::make_unique<PostProcessComponent>(*this);
}

// ============================================================================
// ParticleSystemComponent
// ============================================================================

const TypeDesc& ParticleSystemComponent::StaticTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<ParticleSystemComponent>("ParticleSystem", "GPU galaxy particle simulation parameters (Z-up)")
        .Field("enabled", &ParticleSystemComponent::enabled_).Summary().Default(true)
        .Field("count", &ParticleSystemComponent::count_).Summary().Range(1.0, 4000000.0).Default(1000000u)
            .OnChanged([](ParticleSystemComponent& p) { p.RequestReset(); })
        .Field("gas_ratio", &ParticleSystemComponent::gasRatio_).Summary().Range(0.0, 1.0).Default(0.2f)
            .OnChanged([](ParticleSystemComponent& p) { p.RequestReset(); })
        .Field("seed", &ParticleSystemComponent::seed_).Summary().Default(42u)
            .OnChanged([](ParticleSystemComponent& p) { p.RequestReset(); })
        .Field("paused", &ParticleSystemComponent::paused_).Summary().Default(false)
        .Field("time_scale", &ParticleSystemComponent::timeScale_).Range(0.05, 8.0).Default(1.0f)
        .Field("gravity", &ParticleSystemComponent::gravity_).Range(0.5, 64.0).Default(16.0f)
        .Field("inner_radius", &ParticleSystemComponent::innerRadius_).Range(0.1, 20.0).Unit("meters").Default(1.2f)
        .Field("outer_radius", &ParticleSystemComponent::outerRadius_).Range(1.0, 100.0).Unit("meters").Default(14.0f)
        .Field("disturbance", &ParticleSystemComponent::disturbance_).Range(0.0, 2.0).Default(0.16f)
        .Field("drag", &ParticleSystemComponent::drag_).Range(0.0, 1.0).Default(0.024f)
        .Field("thickness", &ParticleSystemComponent::thickness_).Range(0.0, 1.0).Default(0.16f)
        .Field("gas_size_range", &ParticleSystemComponent::gasSizeRange_)
            .OnChanged([](ParticleSystemComponent& p) { p.MarkAppearanceDirty(); })
        .Field("dust_size_range", &ParticleSystemComponent::dustSizeRange_)
            .OnChanged([](ParticleSystemComponent& p) { p.MarkAppearanceDirty(); })
        .Field("gas_color_low", &ParticleSystemComponent::gasColorLow_).AsColor().Range(0.0, 1.0)
            .OnChanged([](ParticleSystemComponent& p) { p.MarkAppearanceDirty(); })
        .Field("gas_color_high", &ParticleSystemComponent::gasColorHigh_).AsColor().Range(0.0, 1.0)
            .OnChanged([](ParticleSystemComponent& p) { p.MarkAppearanceDirty(); })
        .Field("dust_color_low", &ParticleSystemComponent::dustColorLow_).AsColor().Range(0.0, 1.0)
            .OnChanged([](ParticleSystemComponent& p) { p.MarkAppearanceDirty(); })
        .Field("dust_color_high", &ParticleSystemComponent::dustColorHigh_).AsColor().Range(0.0, 1.0)
            .OnChanged([](ParticleSystemComponent& p) { p.MarkAppearanceDirty(); })
        .Field("gas_opacity", &ParticleSystemComponent::gasOpacity_).Range(0.0, 4.0).Default(1.0f)
        .Field("sim_time", &ParticleSystemComponent::simTime_).ReadOnly().Unit("seconds")
        .Action("reset", "Restart GPU particle simulation with optional seed or count.",
            R"({"properties":{"count":{"type":"integer"},"seed":{"type":"integer"}},"type":"object"})"_schema,
            AgentPermission::RuntimeMutate,
            [](ParticleSystemComponent& p, const nlohmann::json& args, bool& ok, std::string& err) -> nlohmann::json {
                if (const auto it = args.find("seed"); it != args.end())
                {
                    std::uint64_t seedVal = 0;
                    if (!ReflectionDetail::ParseUInt64(*it, seedVal, 0.0,
                        static_cast<double>((std::numeric_limits<unsigned>::max)()), err))
                    {
                        ok = false;
                        err = "seed must be an unsigned 32-bit integer: " + err;
                        return nlohmann::json::object();
                    }
                    p.seed_ = static_cast<unsigned>(seedVal);
                }
                if (const auto it = args.find("count"); it != args.end())
                {
                    std::uint64_t countVal = 0;
                    if (!ReflectionDetail::ParseUInt64(*it, countVal, 1.0, 4000000.0, err))
                    {
                        ok = false;
                        err = "count must be an integer in [1, 4000000]: " + err;
                        return nlohmann::json::object();
                    }
                    p.count_ = static_cast<unsigned>(countVal);
                }
                p.RequestReset();
                p.MarkSceneDirty("particle.reset");
                ok = true;
                return p.Serialize(AgentDetailLevel::Summary);
            })
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> ParticleSystemComponent::Clone() const
{
    return std::make_unique<ParticleSystemComponent>(*this);
}

} // namespace Aurora
