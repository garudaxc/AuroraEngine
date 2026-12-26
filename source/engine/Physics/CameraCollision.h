#pragma once

#include "Math/Vector.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/SceneComponents.h"

namespace Aurora
{

struct CameraCollisionConfig
{
    bool enabled = true;
    float probeRadius = 0.22f;
    float minDistance = 0.65f;
    float wallOffset = 0.05f;
    float recoverRate = 10.0f;
    float terrainClearance = 0.25f;
};

struct CameraCollisionResult
{
    Vector3f resolvedEye = Vector3f::ZERO;
    float resolvedDistance = 0.0f;
    bool occluded = false;
    bool terrainClamped = false;
};

// Spring-arm camera obstruction & terrain-clearance solver:
//   - Immediate pull-in on obstruction (zero clip frames)
//   - Smooth exponential recovery when line of sight opens
//   - Enforces minimum vertical clearance above terrain heightfield
CameraCollisionResult SolveCameraCollision(const PhysicsWorld& world,
    const Vector3f& anchor,
    const Vector3f& desiredEye,
    float desiredDistance,
    float& inOutCurrentDistance,
    float dt,
    const CameraCollisionConfig& config,
    bool snapImmediate = false,
    NodeId ignoreNodeId = InvalidNodeId);

// Applies SolveCameraCollision directly onto a Follow/Orbit CameraComponent and updates its owner node transform.
CameraCollisionResult ApplyCameraCollisionToComponent(const PhysicsWorld& world,
    CameraComponent& camera,
    float dt,
    bool snapImmediate = false,
    NodeId ignoreNodeId = InvalidNodeId);

} // namespace Aurora
