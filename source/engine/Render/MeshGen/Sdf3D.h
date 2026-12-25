#pragma once

#include "Render/MeshGen/Heightfield2D.h"
#include "Render/MeshGen/MeshGenTypes.h"
#include "Render/MeshGen/Sdf2D.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Aurora::MeshGen
{

class Sdf3DNode
{
public:
    virtual ~Sdf3DNode() = default;
    virtual SdfSample Eval(const Vector3f& p) const = 0;
    virtual AABB EstimateBounds() const = 0;
    virtual float Lipschitz() const { return 1.0f; }
};

using Sdf3DPtr = std::shared_ptr<const Sdf3DNode>;

// 3D primitives (right-handed Z-up)
Sdf3DPtr MakeSphere3D(float radius);
Sdf3DPtr MakeBox3D(const Vector3f& size, float round = 0.0f);
Sdf3DPtr MakeCylinder3D(float radius, float height, float round = 0.0f);
Sdf3DPtr MakeCone3D(float radius, float height);
Sdf3DPtr MakeCappedCone3D(float radiusBottom, float radiusTop, float height);
Sdf3DPtr MakeTorus3D(float majorRadius, float minorRadius);
Sdf3DPtr MakeCapsule3D(const Vector3f& a, const Vector3f& b, float radius);
Sdf3DPtr MakeEllipsoid3D(const Vector3f& radii);
Sdf3DPtr MakePlane3D(const Vector3f& normal, float offset);

// 2D / Heightfield -> 3D elevation ops
Sdf3DPtr MakeExtrude2D(Sdf2DPtr profile, float height, float bevel = 0.0f);
Sdf3DPtr MakeLathe2D(Sdf2DPtr profile, float axisOffset, float sweepDeg = 360.0f);
Sdf3DPtr MakeSweep2D(Sdf2DPtr profile, std::vector<Vector3f> points, bool closed = false,
    int subdivisions = 8, float scaleStart = 1.0f, float scaleEnd = 1.0f,
    float twistDeg = 0.0f, bool capEnds = true);
Sdf3DPtr MakeLoft2D(std::vector<Sdf2DPtr> profiles, std::vector<float> heights);
Sdf3DPtr MakeHeightfield3D(Height2DPtr height, const Vector2f& sizeXY,
    float baseZ = 0.0f, float scaleZ = 1.0f, float thickness = 0.0f, float stepScale = 0.6f);

// 3D boolean ops (propagates material IDs)
Sdf3DPtr MakeBool3D(SdfBoolOp op, Sdf3DPtr a, Sdf3DPtr b, float k = 0.0f);

// 3D domain & morphology modifiers
Sdf3DPtr MakeTransform3D(Sdf3DPtr source, const Vector3f& translate, const Vector3f& eulerDeg, const Vector3f& scale);
Sdf3DPtr MakeRound3D(Sdf3DPtr source, float radius);
Sdf3DPtr MakeShell3D(Sdf3DPtr source, float thickness);
Sdf3DPtr MakeMirror3D(Sdf3DPtr source, int axis, float offset = 0.0f);
Sdf3DPtr MakeRepeat3D(Sdf3DPtr source, const Vector3f& spacing, const Vector3f& countMin, const Vector3f& countMax);
Sdf3DPtr MakePolarRepeat3D(Sdf3DPtr source, int count, int axis = 2, float offsetDeg = 0.0f);
Sdf3DPtr MakeBend3D(Sdf3DPtr source, float angleDeg, int axis = 0, int bendAxis = 2);
Sdf3DPtr MakeTwist3D(Sdf3DPtr source, float rateDegPerMeter, int axis = 2);
Sdf3DPtr MakeTaper3D(Sdf3DPtr source, float scaleBottom, float scaleTop, float zMin, float zMax);

enum class DisplaceNoiseType : std::uint8_t
{
    Fbm,
    Ridged,
    Voronoi,
    Gyroid,
};

Sdf3DPtr MakeDisplace3D(Sdf3DPtr source, DisplaceNoiseType noiseType,
    float frequency, float amplitude, int octaves = 4, std::uint64_t seed = 0, float stepScale = 0.7f);

// Material slot assignment
Sdf3DPtr MakeMaterial3D(Sdf3DPtr source, std::uint16_t matId);

} // namespace Aurora::MeshGen
