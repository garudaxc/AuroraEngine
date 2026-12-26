#include "Core/stdheader.h"
#include "Physics/ColliderLoader.h"
#include "Physics/JoltTypeRegistry.h"
#include "tinygltf/json.hpp"

#include <Jolt/Geometry/Triangle.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>

#include <algorithm>
#include <cmath>
#include <fstream>

namespace Aurora
{
namespace
{

constexpr float kMinHalfExtent = 0.01f;
constexpr float kTwoPi = 6.28318530717958647692f;

bool ReadVec3Json(const nlohmann::json& j, Vector3f& out)
{
    if (!j.is_array() || j.size() < 3 || !j[0].is_number() || !j[1].is_number() || !j[2].is_number())
        return false;
    out = Vector3f(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

JPH::ShapeRefC MakeBoxWithCenter(const Vector3f& centerAurora, const Vector3f& halfExtentsAurora)
{
    const float hx = (std::max)(kMinHalfExtent, std::abs(halfExtentsAurora.x));
    const float hy = (std::max)(kMinHalfExtent, std::abs(halfExtentsAurora.y));
    const float hz = (std::max)(kMinHalfExtent, std::abs(halfExtentsAurora.z));
    const float convexRadius = (std::min)(0.02f, (std::min)(hx, (std::min)(hy, hz)) * 0.5f);
    JPH::BoxShapeSettings boxSettings(ToJoltScale(Vector3f(hx, hy, hz)), convexRadius);
    const auto res = boxSettings.Create();
    if (!res.IsValid())
        return nullptr;
    return WrapWithLocalOffset(res.Get(), centerAurora);
}

} // namespace

JPH::ShapeRefC WrapWithLocalOffset(const JPH::ShapeRefC& shape, const Vector3f& localOffset)
{
    if (!shape)
        return nullptr;
    if (localOffset.LengthSQ() <= 1e-8f)
        return shape;
    JPH::RotatedTranslatedShapeSettings rt(ToJoltVec3(localOffset), JPH::Quat::sIdentity(), shape.GetPtr());
    const auto res = rt.Create();
    return res.IsValid() ? res.Get() : shape;
}

JPH::ShapeRefC WrapWithSafeScale(const JPH::ShapeRefC& shape, const Vector3f& auroraScale)
{
    if (!shape)
        return nullptr;
    const float sx = std::abs(auroraScale.x);
    const float sy = std::abs(auroraScale.y);
    const float sz = std::abs(auroraScale.z);
    if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz))
        return shape;
    if (std::abs(sx - 1.0f) < 1e-4f && std::abs(sy - 1.0f) < 1e-4f && std::abs(sz - 1.0f) < 1e-4f)
        return shape;

    JPH::Vec3 jScale = ToJoltScale(Vector3f(
        (std::max)(0.005f, sx),
        (std::max)(0.005f, sy),
        (std::max)(0.005f, sz)));

    if (!shape->IsValidScale(jScale))
        jScale = shape->MakeScaleValid(jScale);

    if (jScale.IsClose(JPH::Vec3::sReplicate(1.0f), 1e-6f))
        return shape;

    JPH::ScaledShapeSettings scaledSettings(shape.GetPtr(), jScale);
    const auto res = scaledSettings.Create();
    return res.IsValid() ? res.Get() : shape;
}

JPH::ShapeRefC BuildBoxShapeFromAabb(const AABB& localBounds)
{
    EnsureAuroraPhysicsInitialized();
    if (localBounds.vMin.x > localBounds.vMax.x ||
        localBounds.vMin.y > localBounds.vMax.y ||
        localBounds.vMin.z > localBounds.vMax.z)
    {
        return MakeBoxWithCenter(Vector3f::ZERO, Vector3f(0.5f, 0.5f, 0.5f));
    }
    const Vector3f center = (localBounds.vMin + localBounds.vMax) * 0.5f;
    const Vector3f half = (localBounds.vMax - localBounds.vMin) * 0.5f;
    return MakeBoxWithCenter(center, half);
}

JPH::ShapeRefC BuildPrimitiveColliderShape(PrimitiveKind kind, const Vector3f& size)
{
    EnsureAuroraPhysicsInitialized();
    const float sx = (std::max)(0.02f, std::abs(size.x));
    const float sy = (std::max)(0.02f, std::abs(size.y));
    const float sz = (std::max)(0.02f, std::abs(size.z));

    switch (kind)
    {
    case PrimitiveKind::Box:
        return MakeBoxWithCenter(Vector3f::ZERO, Vector3f(sx * 0.5f, sy * 0.5f, sz * 0.5f));
    case PrimitiveKind::Plane:
        // Plane top surface sits exactly at z = 0 with a 4cm solid slab underneath.
        return MakeBoxWithCenter(Vector3f(0.0f, 0.0f, -0.02f), Vector3f(sx * 0.5f, sy * 0.5f, 0.02f));
    case PrimitiveKind::Sphere:
    {
        const float r = (std::max)(kMinHalfExtent, 0.5f * (std::max)(sx, (std::max)(sy, sz)));
        JPH::SphereShapeSettings s(r);
        const auto res = s.Create();
        return res.IsValid() ? res.Get() : MakeBoxWithCenter(Vector3f::ZERO, Vector3f(r, r, r));
    }
    case PrimitiveKind::Cylinder:
    {
        const float r = (std::max)(kMinHalfExtent, 0.5f * (std::max)(sx, sy));
        const float hh = (std::max)(kMinHalfExtent, 0.5f * sz);
        const float convexRadius = (std::min)(0.02f, (std::min)(r, hh) * 0.5f);
        JPH::CylinderShapeSettings cyl(hh, r, convexRadius);
        const auto res = cyl.Create();
        return res.IsValid() ? res.Get() : MakeBoxWithCenter(Vector3f::ZERO, Vector3f(r, r, hh));
    }
    case PrimitiveKind::Cone:
    {
        std::vector<Vector3f> pts;
        pts.reserve(13);
        const float rx = sx * 0.5f;
        const float ry = sy * 0.5f;
        const float hz = sz * 0.5f;
        pts.push_back(Vector3f(0.0f, 0.0f, hz));
        for (int i = 0; i < 12; ++i)
        {
            const float a = (static_cast<float>(i) / 12.0f) * kTwoPi;
            pts.push_back(Vector3f(std::cos(a) * rx, std::sin(a) * ry, -hz));
        }
        return BuildConvexHullColliderShape(pts);
    }
    default:
        return MakeBoxWithCenter(Vector3f::ZERO, Vector3f(sx * 0.5f, sy * 0.5f, sz * 0.5f));
    }
}

JPH::ShapeRefC BuildConvexHullColliderShape(const std::vector<Vector3f>& localPositions)
{
    EnsureAuroraPhysicsInitialized();
    AABB bounds;
    JPH::Array<JPH::Vec3> joltPoints;
    joltPoints.reserve(localPositions.size());
    for (const auto& p : localPositions)
    {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
            continue;
        bounds.Merge(p);
        joltPoints.push_back(ToJoltVec3(p));
    }
    if (joltPoints.size() >= 4)
    {
        const Vector3f dims = bounds.vMax - bounds.vMin;
        const float minDim = (std::min)(dims.x, (std::min)(dims.y, dims.z));
        const float maxConvexRadius = std::clamp(minDim * 0.25f, 0.0f, 0.02f);
        JPH::ConvexHullShapeSettings hullSettings(joltPoints, maxConvexRadius);
        const auto res = hullSettings.Create();
        if (res.IsValid())
            return res.Get();
    }
    return BuildBoxShapeFromAabb(bounds);
}

JPH::ShapeRefC BuildTriangleMeshColliderShape(const std::vector<Vector3f>& localPositions,
    const std::vector<std::uint32_t>& indices)
{
    EnsureAuroraPhysicsInitialized();
    if (localPositions.size() < 3 || indices.size() < 3)
        return nullptr;

    AABB bounds;
    JPH::VertexList joltVerts;
    joltVerts.reserve(localPositions.size());
    for (const auto& p : localPositions)
    {
        bounds.Merge(p);
        const JPH::Vec3 jv = ToJoltVec3(p);
        joltVerts.push_back(JPH::Float3(jv.GetX(), jv.GetY(), jv.GetZ()));
    }

    JPH::IndexedTriangleList joltTris;
    joltTris.reserve(indices.size() / 3u);
    const std::size_t vertCount = localPositions.size();
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3u)
    {
        const std::uint32_t i0 = indices[i + 0];
        const std::uint32_t i1 = indices[i + 1];
        const std::uint32_t i2 = indices[i + 2];
        if (i0 < vertCount && i1 < vertCount && i2 < vertCount && i0 != i1 && i1 != i2 && i0 != i2)
        {
            // ToJolt has det = +1, so original triangle winding is strictly preserved.
            joltTris.push_back(JPH::IndexedTriangle(i0, i1, i2));
        }
    }
    if (joltTris.empty())
        return BuildBoxShapeFromAabb(bounds);

    JPH::MeshShapeSettings meshSettings(std::move(joltVerts), std::move(joltTris));
    const auto res = meshSettings.Create();
    if (res.IsValid())
        return res.Get();
    return BuildBoxShapeFromAabb(bounds);
}

bool BuildShapeFromColliderJson(const std::filesystem::path& colliderJsonPath,
    JPH::ShapeRefC& outShape,
    std::string& error)
{
    EnsureAuroraPhysicsInitialized();
    outShape = nullptr;
    error.clear();

    std::ifstream in(colliderJsonPath, std::ios::binary);
    if (!in)
    {
        error = "Could not open collider.json: " + colliderJsonPath.u8string();
        return false;
    }

    nlohmann::json doc;
    try
    {
        in >> doc;
    }
    catch (const std::exception& e)
    {
        error = std::string("Invalid JSON in collider.json: ") + e.what();
        return false;
    }
    if (!doc.is_object())
    {
        error = "collider.json root must be a JSON object.";
        return false;
    }

    AABB fallbackBounds;
    Vector3f bmin, bmax;
    if (doc.contains("bounds_min") && doc.contains("bounds_max") &&
        ReadVec3Json(doc["bounds_min"], bmin) && ReadVec3Json(doc["bounds_max"], bmax))
    {
        fallbackBounds = AABB(bmin, bmax);
    }

    const std::string kind = doc.value("kind", std::string("box"));
    if (kind == "convex_hull")
    {
        std::vector<Vector3f> pts;
        if (doc.contains("hull_vertices") && doc["hull_vertices"].is_array())
        {
            pts.reserve(doc["hull_vertices"].size());
            for (const auto& item : doc["hull_vertices"])
            {
                Vector3f p;
                if (ReadVec3Json(item, p))
                    pts.push_back(p);
            }
        }
        if (pts.size() >= 4)
        {
            outShape = BuildConvexHullColliderShape(pts);
            if (outShape)
                return true;
        }
        outShape = BuildBoxShapeFromAabb(fallbackBounds);
        return outShape != nullptr;
    }

    if (kind == "capsule")
    {
        const float radius = (std::max)(kMinHalfExtent, doc.value("radius", 0.25f));
        const float totalHeight = (std::max)(radius * 2.0f + 0.002f, doc.value("height", radius * 2.0f + 1.0f));
        Vector3f base = Vector3f::ZERO;
        if (doc.contains("base"))
            ReadVec3Json(doc["base"], base);

        const float halfCylHeight = (std::max)(0.001f, totalHeight * 0.5f - radius);
        JPH::CapsuleShapeSettings capSettings(halfCylHeight, radius);
        const auto res = capSettings.Create();
        if (res.IsValid())
        {
            const Vector3f center(base.x, base.y, base.z + totalHeight * 0.5f);
            outShape = WrapWithLocalOffset(res.Get(), center);
            if (outShape)
                return true;
        }
        outShape = BuildBoxShapeFromAabb(fallbackBounds);
        return outShape != nullptr;
    }

    // Default: "box"
    outShape = BuildBoxShapeFromAabb(fallbackBounds);
    if (!outShape)
    {
        error = "Failed to create fallback box shape from collider.json.";
        return false;
    }
    return true;
}

JPH::ShapeRefC ColliderShapeCache::GetOrLoadAssetShape(const AssetCatalogEntry& entry, std::string& error)
{
    EnsureAuroraPhysicsInitialized();
    error.clear();
    if (const auto it = cache_.find(entry.id); it != cache_.end())
        return it->second;

    JPH::ShapeRefC shape;
    if (!entry.collider.file.empty())
    {
        const std::filesystem::path colliderPath = entry.ResolveAssetFile(entry.collider.file);
        std::error_code ec;
        if (std::filesystem::exists(colliderPath, ec))
            BuildShapeFromColliderJson(colliderPath, shape, error);
    }

    if (!shape)
    {
        // Fallback to catalog physical dimensions box resting at z = [0, dims.z]
        const float dx = (std::max)(0.05f, entry.metrics.dimensionsM[0]);
        const float dy = (std::max)(0.05f, entry.metrics.dimensionsM[1]);
        const float dz = (std::max)(0.05f, entry.metrics.dimensionsM[2]);
        const AABB box(Vector3f(-dx * 0.5f, -dy * 0.5f, 0.0f), Vector3f(dx * 0.5f, dy * 0.5f, dz));
        shape = BuildBoxShapeFromAabb(box);
    }

    cache_.emplace(entry.id, shape);
    return shape;
}

} // namespace Aurora
