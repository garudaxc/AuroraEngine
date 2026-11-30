#pragma once

#include "Math/Vector.h"

#include <cstdint>
#include <vector>

namespace Aurora
{
struct TangentCorner
{
    Vector3f position;
    Vector3f normal;
    Vector2f uv;
};

// The fourth component is the bitangent sign, or zero for an unusable frame.
Vector4f MakeTangent(const Vector3f& normal, const Vector3f& tangent, const Vector3f& bitangent);
std::vector<Vector4f> ComputeCornerTangents(const std::vector<TangentCorner>& corners);
void CalculateTangentArray(long vertexCount, const Vector3f* positions, const Vector3f* normals,
    const Vector2f* uvs, long triangleCount, const std::uint32_t* indices, Vector4f* tangents);
}
