#include "Core/stdheader.h"
#include "Physics/CameraCollision.h"
#include "Scene/SceneNode.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{

CameraCollisionResult SolveCameraCollision(const PhysicsWorld& world,
    const Vector3f& anchor,
    const Vector3f& desiredEye,
    float desiredDistance,
    float& inOutCurrentDistance,
    float dt,
    const CameraCollisionConfig& config,
    bool snapImmediate,
    NodeId ignoreNodeId)
{
    CameraCollisionResult out;
    const Vector3f offset = desiredEye - anchor;
    const float rawDist = offset.Length();
    const float targetDist = (desiredDistance > 1e-4f) ? desiredDistance : rawDist;
    if (!config.enabled || !world.IsInitialized() || rawDist <= 1e-4f)
    {
        inOutCurrentDistance = targetDist;
        out.resolvedEye = desiredEye;
        out.resolvedDistance = targetDist;
        return out;
    }

    const Vector3f dir = offset * (1.0f / rawDist);
    const float minDist = std::clamp(config.minDistance, 0.1f, targetDist);
    const float probeRadius = std::clamp(config.probeRadius, 0.04f, 1.0f);

    float safeDist = targetDist;
    PhysicsHit hit;
    if (world.SweepSphere(anchor, anchor + dir * targetDist, probeRadius, kPhysicsMaskWorld, hit, ignoreNodeId))
    {
        safeDist = std::clamp(hit.fraction * targetDist - config.wallOffset, minDist, targetDist);
        out.occluded = safeDist < targetDist - 1e-3f;
    }

    if (snapImmediate || inOutCurrentDistance <= 1e-4f || safeDist <= inOutCurrentDistance)
    {
        // Fast pull-in: never clip into terrain or walls even for a single frame.
        inOutCurrentDistance = safeDist;
    }
    else if (dt > 0.0f)
    {
        // A checkpoint restore has zero elapsed time. Preserve any recovery in progress.
        const float rate = (std::max)(0.0f, config.recoverRate);
        const float alpha = (rate > 0.0f) ? (1.0f - std::exp(-rate * dt)) : 1.0f;
        inOutCurrentDistance += (safeDist - inOutCurrentDistance) * alpha;
    }

    inOutCurrentDistance = std::clamp(inOutCurrentDistance, minDist, targetDist);
    Vector3f eye = anchor + dir * inOutCurrentDistance;

    // Secondary terrain surface clearance protection (guards low pitch / grazing angles).
    float terrainZ = 0.0f;
    if (world.SampleTerrainHeight(eye.x, eye.y, terrainZ))
    {
        const float minAllowedZ = terrainZ + (std::max)(0.0f, config.terrainClearance);
        if (eye.z < minAllowedZ)
        {
            eye.z = minAllowedZ;
            out.terrainClamped = true;
        }
    }

    out.resolvedEye = eye;
    out.resolvedDistance = (eye - anchor).Length();
    return out;
}

CameraCollisionResult ApplyCameraCollisionToComponent(const PhysicsWorld& world,
    CameraComponent& camera,
    float dt,
    bool snapImmediate,
    NodeId ignoreNodeId)
{
    CameraCollisionResult result;
    SceneNode* owner = camera.Owner();
    if (!owner || camera.rigMode_ == CameraRigMode::Free)
        return result;

    camera.ClampRigAngles();
    const float cp = std::cos(camera.orbitPitch_);
    const float sp = std::sin(camera.orbitPitch_);
    const Vector3f lookDir(cp * std::cos(camera.orbitYaw_), cp * std::sin(camera.orbitYaw_), -sp);
    Vector3f desiredEye = camera.orbitTarget_ - lookDir * camera.orbitDistance_;
    if (desiredEye.z < camera.minEyeZ_)
        desiredEye.z = camera.minEyeZ_;

    CameraCollisionConfig cfg;
    cfg.enabled = camera.collisionEnabled_;
    cfg.probeRadius = camera.collisionProbeRadius_;
    cfg.minDistance = camera.collisionMinDistance_;
    cfg.recoverRate = camera.collisionRecoverRate_;
    cfg.terrainClearance = camera.terrainClearance_;

    if (camera.resolvedOrbitDistance_ <= 1e-4f || snapImmediate)
        camera.resolvedOrbitDistance_ = camera.orbitDistance_;

    result = SolveCameraCollision(world, camera.orbitTarget_, desiredEye, camera.orbitDistance_,
        camera.resolvedOrbitDistance_, dt, cfg, snapImmediate, ignoreNodeId);

    Vector3f finalEye = result.resolvedEye;
    if (finalEye.z < camera.minEyeZ_)
        finalEye.z = camera.minEyeZ_;

    Transform worldTf = owner->WorldTransform();
    Vector3f upHint = Vector3f::UNIT_Z;
    if (std::abs(lookDir.Dot(upHint)) > 0.995f)
        upHint = Vector3f(std::cos(camera.orbitYaw_), std::sin(camera.orbitYaw_), 0.0f);
    worldTf.LookAt(finalEye, camera.orbitTarget_, upHint);
    worldTf.SetScale(Vector3f::ONE);
    owner->SetWorldTransform(worldTf);
    result.resolvedEye = finalEye;
    return result;
}

} // namespace Aurora
