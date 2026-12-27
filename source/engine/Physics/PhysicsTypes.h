#pragma once

#include "Math/Quaternion.h"
#include "Math/Vector.h"
#include "Scene/SceneNode.h"

#include <Jolt/Jolt.h>
#include <Jolt/Math/Quat.h>
#include <Jolt/Math/Vec3.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>

#include <cmath>
#include <cstdint>

namespace Aurora
{

// ============================================================================
// Right-Handed Coordinate Mapping: Aurora (Z-up) <-> Jolt (Y-up)
//
// Orthogonal rotation Rx(-90 deg) with det = +1:
//   ToJolt(x, y, z)    = (x, z, -y)
//   FromJolt(jx,jy,jz) = (jx, -jz, jy)
// Preserves handedness, triangle winding order, and surface normals identically.
// ============================================================================

inline JPH::Vec3 ToJoltVec3(const Vector3f& v)
{
    return JPH::Vec3(v.x, v.z, -v.y);
}

inline JPH::RVec3 ToJoltRVec3(const Vector3f& v)
{
    return JPH::RVec3(v.x, v.z, -v.y);
}

inline Vector3f FromJoltVec3(const JPH::Vec3& v)
{
    return Vector3f(v.GetX(), -v.GetZ(), v.GetY());
}

inline JPH::Vec3 ToJoltScale(const Vector3f& s)
{
    return JPH::Vec3(s.x, s.z, s.y);
}

inline Vector3f FromJoltScale(const JPH::Vec3& s)
{
    return Vector3f(s.GetX(), s.GetZ(), s.GetY());
}

inline JPH::Quat ToJoltQuat(const Quaternionf& q)
{
    const float lenSq = q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z;
    if (lenSq <= 1e-12f || !std::isfinite(lenSq))
        return JPH::Quat::sIdentity();
    const float invLen = 1.0f / std::sqrt(lenSq);
    // Axis maps by ToJolt (det = +1), angle sign unchanged -> (qx, qz, -qy, qw).
    return JPH::Quat(q.x * invLen, q.z * invLen, -q.y * invLen, q.w * invLen);
}

inline Quaternionf FromJoltQuat(const JPH::Quat& q)
{
    const float lenSq = q.GetX() * q.GetX() + q.GetY() * q.GetY() + q.GetZ() * q.GetZ() + q.GetW() * q.GetW();
    if (lenSq <= 1e-12f || !std::isfinite(lenSq))
        return Quaternionf::IDENTITY;
    const float invLen = 1.0f / std::sqrt(lenSq);
    return Quaternionf(q.GetW() * invLen, q.GetX() * invLen, -q.GetZ() * invLen, q.GetY() * invLen);
}

// ============================================================================
// Object Layers & BroadPhase Layers
// ============================================================================

enum class PhysicsLayer : std::uint8_t
{
    Terrain = 0,
    StaticProp = 1,
    Character = 2,
    CameraQuery = 3,
    Kinematic = 4,
    Count = 5,
};

inline constexpr JPH::ObjectLayer ToJoltLayer(PhysicsLayer layer)
{
    return static_cast<JPH::ObjectLayer>(layer);
}

inline constexpr std::uint32_t PhysicsLayerBit(PhysicsLayer layer)
{
    return 1u << static_cast<std::uint32_t>(layer);
}

inline constexpr std::uint32_t kPhysicsMaskTerrain = PhysicsLayerBit(PhysicsLayer::Terrain);
inline constexpr std::uint32_t kPhysicsMaskStatic = PhysicsLayerBit(PhysicsLayer::StaticProp);
inline constexpr std::uint32_t kPhysicsMaskCharacter = PhysicsLayerBit(PhysicsLayer::Character);
inline constexpr std::uint32_t kPhysicsMaskKinematic = PhysicsLayerBit(PhysicsLayer::Kinematic);
inline constexpr std::uint32_t kPhysicsMaskWorld = kPhysicsMaskTerrain | kPhysicsMaskStatic | kPhysicsMaskKinematic;
inline constexpr std::uint32_t kPhysicsMaskAll = kPhysicsMaskWorld | kPhysicsMaskCharacter;

inline const char* PhysicsLayerName(PhysicsLayer layer)
{
    switch (layer)
    {
    case PhysicsLayer::Terrain: return "terrain";
    case PhysicsLayer::StaticProp: return "static";
    case PhysicsLayer::Kinematic: return "kinematic";
    case PhysicsLayer::Character: return "character";
    case PhysicsLayer::CameraQuery: return "camera";
    default: return "unknown";
    }
}

namespace PhysicsBroadPhaseLayers
{
inline constexpr JPH::BroadPhaseLayer NonMoving(0);
inline constexpr JPH::BroadPhaseLayer Moving(1);
inline constexpr JPH::uint NumLayers = 2;
} // namespace PhysicsBroadPhaseLayers

class AuroraBroadPhaseLayerInterface final : public JPH::BroadPhaseLayerInterface
{
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return PhysicsBroadPhaseLayers::NumLayers; }

    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override
    {
        switch (static_cast<PhysicsLayer>(inLayer))
        {
        case PhysicsLayer::Terrain:
        case PhysicsLayer::StaticProp:
            return PhysicsBroadPhaseLayers::NonMoving;
        case PhysicsLayer::Kinematic:
        case PhysicsLayer::Character:
        case PhysicsLayer::CameraQuery:
        default:
            return PhysicsBroadPhaseLayers::Moving;
        }
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override
    {
        switch (static_cast<JPH::BroadPhaseLayer::Type>(inLayer))
        {
        case 0: return "NON_MOVING";
        case 1: return "MOVING";
        default: return "INVALID";
        }
    }
#endif
};

class AuroraObjectVsBroadPhaseLayerFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
    bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
    {
        switch (static_cast<PhysicsLayer>(inLayer1))
        {
        case PhysicsLayer::Terrain:
        case PhysicsLayer::StaticProp:
            return inLayer2 == PhysicsBroadPhaseLayers::Moving;
        case PhysicsLayer::Kinematic:
        case PhysicsLayer::Character:
        case PhysicsLayer::CameraQuery:
            return true;
        default:
            return false;
        }
    }
};

class AuroraObjectLayerPairFilter final : public JPH::ObjectLayerPairFilter
{
public:
    bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override
    {
        const auto a = static_cast<PhysicsLayer>(inObject1);
        const auto b = static_cast<PhysicsLayer>(inObject2);
        switch (a)
        {
        case PhysicsLayer::Terrain:
        case PhysicsLayer::StaticProp:
        case PhysicsLayer::Kinematic:
            return b == PhysicsLayer::Character || b == PhysicsLayer::CameraQuery;
        case PhysicsLayer::Character:
            return b == PhysicsLayer::Terrain || b == PhysicsLayer::StaticProp || b == PhysicsLayer::Kinematic || b == PhysicsLayer::Character;
        case PhysicsLayer::CameraQuery:
            return b == PhysicsLayer::Terrain || b == PhysicsLayer::StaticProp || b == PhysicsLayer::Kinematic;
        default:
            return false;
        }
    }
};

// ============================================================================
// Query Shapes & Hit Results (Aurora Z-up world coordinates)
// ============================================================================

enum class PhysicsSweepShapeType : std::uint8_t
{
    Sphere = 0,
    Capsule = 1,
    Box = 2,
};

struct PhysicsSweepShape
{
    PhysicsSweepShapeType type = PhysicsSweepShapeType::Sphere;
    float radius = 0.25f;
    float halfHeight = 0.5f; // capsule cylinder half-height (total height = 2*halfHeight + 2*radius)
    Vector3f boxHalfExtents{0.5f, 0.5f, 0.5f};

    static PhysicsSweepShape Sphere(float r)
    {
        PhysicsSweepShape s;
        s.type = PhysicsSweepShapeType::Sphere;
        s.radius = r;
        return s;
    }

    static PhysicsSweepShape Capsule(float r, float totalHeight)
    {
        PhysicsSweepShape s;
        s.type = PhysicsSweepShapeType::Capsule;
        s.radius = r;
        s.halfHeight = (totalHeight > r * 2.0f) ? (totalHeight * 0.5f - r) : 0.001f;
        return s;
    }

    static PhysicsSweepShape Box(const Vector3f& halfExtents)
    {
        PhysicsSweepShape s;
        s.type = PhysicsSweepShapeType::Box;
        s.boxHalfExtents = halfExtents;
        return s;
    }
};

struct PhysicsHit
{
    bool hit = false;
    float fraction = 1.0f;
    float distance = 0.0f;
    Vector3f point = Vector3f::ZERO;
    Vector3f normal = Vector3f::UNIT_Z;
    float slopeDeg = 0.0f;
    NodeId nodeId = InvalidNodeId;
    std::uint32_t instanceIndex = 0;
    PhysicsLayer layer = PhysicsLayer::StaticProp;
};

struct PhysicsWorldStats
{
    bool initialized = false;
    bool deterministicSingleThread = false;
    bool hasDefaultGroundPlane = false;
    std::uint32_t terrainBodyCount = 0;
    std::uint32_t terrainSampleResolution = 0;
    std::uint32_t kinematicBodyCount = 0;
    std::uint32_t staticBodyCount = 0;
    std::uint32_t instanceColliderCount = 0;
    std::uint32_t sharedAssetShapeCount = 0;
    std::uint32_t totalBodyCount = 0;
    double lastSyncMs = 0.0;
};

} // namespace Aurora
