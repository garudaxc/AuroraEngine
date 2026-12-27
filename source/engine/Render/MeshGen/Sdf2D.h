#pragma once

#include "Render/MeshGen/MeshGenTypes.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Aurora::MeshGen
{

class Sdf2DNode
{
public:
    virtual ~Sdf2DNode() = default;
    virtual float Eval(const Vector2f& p) const = 0;
    virtual AABB2D EstimateBounds() const = 0;
    virtual float Lipschitz() const { return 1.0f; }
};

using Sdf2DPtr = std::shared_ptr<const Sdf2DNode>;

// 2D primitives
Sdf2DPtr MakeCircle2D(float radius);
Sdf2DPtr MakeBox2D(const Vector2f& size, float round = 0.0f);
Sdf2DPtr MakeEllipse2D(const Vector2f& radii);
Sdf2DPtr MakeRing2D(float outerRadius, float innerRadius);
Sdf2DPtr MakeRegularPolygon2D(float radius, int sides);
Sdf2DPtr MakeStar2D(float outerRadius, float innerRadius, int points);
Sdf2DPtr MakeCapsule2D(const Vector2f& a, const Vector2f& b, float radius);
Sdf2DPtr MakeArc2D(float radius, float apertureDeg, float thickness, float angleOffsetDeg = 0.0f);
Sdf2DPtr MakePolygon2D(std::vector<Vector2f> points);

// 2D boolean ops
enum class SdfBoolOp : std::uint8_t
{
    Union,
    Subtract,
    Intersect,
    SmoothUnion,
    SmoothSubtract,
    SmoothIntersect,
};
Sdf2DPtr MakeBool2D(SdfBoolOp op, Sdf2DPtr a, Sdf2DPtr b, float k = 0.0f);

// 2D domain / morphology modifiers
Sdf2DPtr MakeTransform2D(Sdf2DPtr source, const Vector2f& translate, float rotateDeg, const Vector2f& scale);
Sdf2DPtr MakeMirror2D(Sdf2DPtr source, int axis, float offset = 0.0f);
Sdf2DPtr MakeRepeat2D(Sdf2DPtr source, const Vector2f& spacing, const Vector2f& countMin, const Vector2f& countMax);
Sdf2DPtr MakePolarRepeat2D(Sdf2DPtr source, int count, float offsetDeg = 0.0f);
Sdf2DPtr MakeRound2D(Sdf2DPtr source, float radius);
Sdf2DPtr MakeOnion2D(Sdf2DPtr source, float thickness);

// Contour extraction & analytic 2D->3D meshing
struct ContourLoop
{
    std::vector<Vector2f> points; // Closed implicitly (last connects to first)
    float signedArea = 0.0f;      // > 0 CCW outer loop, < 0 CW hole
};

// Input must be a simple, counterclockwise loop. Indices address the original points.
bool TriangulateSimpleLoop(const std::vector<Vector2f>& loop, std::vector<std::array<std::uint32_t, 3>>& triangles);

bool ExtractSdf2DContours(const Sdf2DNode& sdf,
    const AABB2D& bounds,
    std::uint32_t resolution,
    float simplifyAngleDeg,
    std::vector<ContourLoop>& outLoops,
    std::string& error);

bool BuildContourExtrudeMesh(const std::vector<ContourLoop>& loops,
    float height,
    float bevel,
    std::uint32_t bevelSegments,
    const std::string& materialSlot,
    float uvWorldScale,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error);

bool BuildContourLatheMesh(const std::vector<ContourLoop>& loops,
    float axisOffset,
    float sweepDeg,
    std::uint32_t segments,
    const std::string& materialSlot,
    float uvWorldScale,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error);

} // namespace Aurora::MeshGen
