#include "Core/stdheader.h"
#include "Scene/TangentSpace.h"

#include <array>
#include <cmath>
#include <map>

namespace Aurora
{
namespace
{
struct TangentBasis
{
    Vector3f tangent = Vector3f::ZERO;
    Vector3f bitangent = Vector3f::ZERO;

    void Add(const TangentBasis& other)
    {
        tangent += other.tangent;
        bitangent += other.bitangent;
    }
};

bool Finite(const Vector3f& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool TriangleBasis(const TangentCorner& a, const TangentCorner& b, const TangentCorner& c, TangentBasis& result)
{
    const auto p = b.position - a.position;
    const auto q = c.position - a.position;
    const auto u = b.uv - a.uv;
    const auto v = c.uv - a.uv;
    const float determinant = u.x * v.y - v.x * u.y;
    const float uvScale = std::hypot(u.x, u.y) * std::hypot(v.x, v.y);
    const float area = Vector3f::Cross(p, q).LengthSQ();
    if (!(area > 0.0f) || !std::isfinite(area) || !std::isfinite(determinant) ||
        !(std::abs(determinant) > uvScale * 1e-7f))
        return false;
    const float reciprocal = 1.0f / determinant;
    result.tangent = (p * v.y - q * u.y) * reciprocal;
    result.bitangent = (q * u.x - p * v.x) * reciprocal;
    return Finite(result.tangent) && Finite(result.bitangent);
}
}

Vector4f MakeTangent(const Vector3f& normal, const Vector3f& tangent, const Vector3f& bitangent)
{
    const float normalLength = normal.LengthSQ();
    if (!(normalLength > 0.0f) || !std::isfinite(normalLength))
        return Vector4f::ZERO;
    const auto n = normal * (1.0f / std::sqrt(normalLength));
    auto t = tangent - n * Vector3f::Dot(n, tangent);
    const float length = t.LengthSQ();
    if (!(length > 0.0f) || !std::isfinite(length))
        return Vector4f::ZERO;
    t *= 1.0f / std::sqrt(length);
    const float orientation = Vector3f::Dot(Vector3f::Cross(n, t), bitangent);
    if (orientation == 0.0f || !std::isfinite(orientation))
        return Vector4f::ZERO;
    return {t.x, t.y, t.z, orientation < 0.0f ? -1.0f : 1.0f};
}

std::vector<Vector4f> ComputeCornerTangents(const std::vector<TangentCorner>& corners)
{
    using Key = std::array<float, 9>;
    std::map<Key, TangentBasis> groups;
    std::vector<const TangentBasis*> basisForCorner(corners.size());
    std::vector<Vector4f> tangents(corners.size(), Vector4f::ZERO);
    for (size_t i = 0; i + 2 < corners.size(); i += 3)
    {
        TangentBasis face;
        if (!TriangleBasis(corners[i], corners[i + 1], corners[i + 2], face))
            continue;
        for (size_t j = i; j < i + 3; ++j)
        {
            const auto& corner = corners[j];
            const float sign = MakeTangent(corner.normal, face.tangent, face.bitangent).w;
            if (sign == 0.0f || !Finite(corner.position) ||
                !std::isfinite(corner.uv.x) || !std::isfinite(corner.uv.y))
                continue;
            const Key key{corner.position.x, corner.position.y, corner.position.z,
                corner.normal.x, corner.normal.y, corner.normal.z, corner.uv.x, corner.uv.y, sign};
            auto& group = groups[key];
            group.Add(face);
            basisForCorner[j] = &group;
        }
    }
    for (size_t i = 0; i < corners.size(); ++i)
    {
        if (const auto* basis = basisForCorner[i])
            tangents[i] = MakeTangent(corners[i].normal, basis->tangent, basis->bitangent);
    }
    return tangents;
}

void CalculateTangentArray(long vertexCount, const Vector3f* positions, const Vector3f* normals,
    const Vector2f* uvs, long triangleCount, const std::uint32_t* indices, Vector4f* tangents)
{
    std::vector<TangentBasis> bases(static_cast<size_t>(vertexCount));
    for (long i = 0; i < triangleCount; ++i)
    {
        const auto* triangle = indices + 3 * i;
        const auto corner = [&](size_t j) {
            const auto vertex = triangle[j];
            return TangentCorner{positions[vertex], normals[vertex], uvs[vertex]};
        };
        TangentBasis face;
        if (TriangleBasis(corner(0), corner(1), corner(2), face))
        {
            for (size_t j = 0; j < 3; ++j)
                bases[triangle[j]].Add(face);
        }
    }
    for (long i = 0; i < vertexCount; ++i)
        tangents[i] = MakeTangent(normals[i], bases[i].tangent, bases[i].bitangent);
}
}
