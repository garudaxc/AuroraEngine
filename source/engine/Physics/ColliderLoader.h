#pragma once

#include "Physics/PhysicsTypes.h"
#include "Resource/AssetCatalog.h"
#include "Scene/AABB.h"
#include "Scene/SceneComponents.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aurora
{

// Parses M0 AssetIngest collider.json (convex_hull | capsule | box) into a Jolt Y-up ShapeRefC.
bool BuildShapeFromColliderJson(const std::filesystem::path& colliderJsonPath,
    JPH::ShapeRefC& outShape,
    std::string& error);

// Builds a Jolt shape from an Aurora Z-up AABB (with center offset baked via RotatedTranslatedShape).
JPH::ShapeRefC BuildBoxShapeFromAabb(const AABB& localBounds);

// Builds an analytic Jolt shape matching ProceduralMesh primitive dimensions in Z-up.
JPH::ShapeRefC BuildPrimitiveColliderShape(PrimitiveKind kind, const Vector3f& size);

// Builds a Jolt ConvexHullShape from Aurora Z-up vertices (falls back to AABB box if degenerate).
JPH::ShapeRefC BuildConvexHullColliderShape(const std::vector<Vector3f>& localPositions);

// Builds a Jolt MeshShape from Aurora Z-up indexed triangles (falls back to AABB box if empty/invalid).
JPH::ShapeRefC BuildTriangleMeshColliderShape(const std::vector<Vector3f>& localPositions,
    const std::vector<std::uint32_t>& indices);

// Applies a local offset (Aurora Z-up) around an existing Jolt shape if offset is non-zero.
JPH::ShapeRefC WrapWithLocalOffset(const JPH::ShapeRefC& shape, const Vector3f& localOffset);

// Safely wraps a Jolt shape with a ScaledShape (converting Aurora Z-up scale to Jolt Y-up scale
// and clamping/uniformizing scale when required by sphere/capsule/cylinder constraints).
JPH::ShapeRefC WrapWithSafeScale(const JPH::ShapeRefC& shape, const Vector3f& auroraScale);

// Shared shape cache keyed by AssetCatalog asset_id (avoids re-parsing collider.json across instances/nodes).
class ColliderShapeCache
{
public:
    JPH::ShapeRefC GetOrLoadAssetShape(const AssetCatalogEntry& entry, std::string& error);
    std::size_t Size() const { return cache_.size(); }
    void Clear() { cache_.clear(); }

private:
    std::unordered_map<std::string, JPH::ShapeRefC> cache_;
};

} // namespace Aurora
