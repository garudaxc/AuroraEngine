#include "Render/MeshGen/ProceduralMesh.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{

constexpr float kTwoPi = 6.28318530717958647692f;

void PushVertex(ProceduralMeshData& mesh, const Vector3f& pos, const Vector3f& norm,
    const Vector3f& tan, float tanSign, float u, float v)
{
    GltfStaticVertex vert{};
    vert.position = {pos.x, pos.y, pos.z};
    vert.normal = {norm.x, norm.y, norm.z};
    vert.tangent = {tan.x, tan.y, tan.z, tanSign};
    vert.uv0 = {u, v};
    mesh.vertices.push_back(vert);
    mesh.bounds.Merge(pos);
}

void PushQuad(ProceduralMeshData& mesh, std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d)
{
    mesh.indices.push_back(a);
    mesh.indices.push_back(b);
    mesh.indices.push_back(c);
    mesh.indices.push_back(a);
    mesh.indices.push_back(c);
    mesh.indices.push_back(d);
}

ProceduralMeshData MakeBox(const Vector3f& size)
{
    ProceduralMeshData mesh;
    const float hx = (std::max)(0.001f, size.x) * 0.5f;
    const float hy = (std::max)(0.001f, size.y) * 0.5f;
    const float hz = (std::max)(0.001f, size.z) * 0.5f;

    struct FaceDef
    {
        Vector3f normal;
        Vector3f tangent;
        Vector3f p0, p1, p2, p3;
    };

    const FaceDef faces[6] = {
        {{ 1,  0,  0}, { 0,  1,  0}, { hx, -hy, -hz}, { hx,  hy, -hz}, { hx,  hy,  hz}, { hx, -hy,  hz}},
        {{-1,  0,  0}, { 0, -1,  0}, {-hx,  hy, -hz}, {-hx, -hy, -hz}, {-hx, -hy,  hz}, {-hx,  hy,  hz}},
        {{ 0,  1,  0}, {-1,  0,  0}, { hx,  hy, -hz}, {-hx,  hy, -hz}, {-hx,  hy,  hz}, { hx,  hy,  hz}},
        {{ 0, -1,  0}, { 1,  0,  0}, {-hx, -hy, -hz}, { hx, -hy, -hz}, { hx, -hy,  hz}, {-hx, -hy,  hz}},
        {{ 0,  0,  1}, { 1,  0,  0}, {-hx, -hy,  hz}, { hx, -hy,  hz}, { hx,  hy,  hz}, {-hx,  hy,  hz}},
        {{ 0,  0, -1}, { 1,  0,  0}, {-hx,  hy, -hz}, { hx,  hy, -hz}, { hx, -hy, -hz}, {-hx, -hy, -hz}},
    };

    for (const auto& f : faces)
    {
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        PushVertex(mesh, f.p0, f.normal, f.tangent, 1.0f, 0.0f, 0.0f);
        PushVertex(mesh, f.p1, f.normal, f.tangent, 1.0f, 1.0f, 0.0f);
        PushVertex(mesh, f.p2, f.normal, f.tangent, 1.0f, 1.0f, 1.0f);
        PushVertex(mesh, f.p3, f.normal, f.tangent, 1.0f, 0.0f, 1.0f);
        PushQuad(mesh, base + 0, base + 1, base + 2, base + 3);
    }
    return mesh;
}

ProceduralMeshData MakePlane(const Vector3f& size)
{
    ProceduralMeshData mesh;
    const float hx = (std::max)(0.001f, size.x) * 0.5f;
    const float hy = (std::max)(0.001f, size.y) * 0.5f;
    const Vector3f normal(0.0f, 0.0f, 1.0f);
    const Vector3f tangent(1.0f, 0.0f, 0.0f);
    PushVertex(mesh, {-hx, -hy, 0.0f}, normal, tangent, 1.0f, 0.0f, 0.0f);
    PushVertex(mesh, { hx, -hy, 0.0f}, normal, tangent, 1.0f, 1.0f, 0.0f);
    PushVertex(mesh, { hx,  hy, 0.0f}, normal, tangent, 1.0f, 1.0f, 1.0f);
    PushVertex(mesh, {-hx,  hy, 0.0f}, normal, tangent, 1.0f, 0.0f, 1.0f);
    PushQuad(mesh, 0, 1, 2, 3);
    return mesh;
}

ProceduralMeshData MakeSphere(const Vector3f& size, unsigned segments)
{
    ProceduralMeshData mesh;
    const unsigned slices = std::clamp(segments, 6u, 128u);
    const unsigned stacks = std::clamp(segments / 2, 4u, 64u);
    const float rx = (std::max)(0.001f, size.x) * 0.5f;
    const float ry = (std::max)(0.001f, size.y) * 0.5f;
    const float rz = (std::max)(0.001f, size.z) * 0.5f;

    for (unsigned i = 0; i <= stacks; ++i)
    {
        const float v = static_cast<float>(i) / static_cast<float>(stacks);
        const float phi = (v - 0.5f) * Mathf::PI; // -pi/2 .. +pi/2
        const float cphi = std::cos(phi);
        const float sphi = std::sin(phi);

        for (unsigned j = 0; j <= slices; ++j)
        {
            const float u = static_cast<float>(j) / static_cast<float>(slices);
            const float theta = u * kTwoPi;
            const float ct = std::cos(theta);
            const float st = std::sin(theta);

            const Vector3f pos(rx * cphi * ct, ry * cphi * st, rz * sphi);
            Vector3f norm(cphi * ct / rx, cphi * st / ry, sphi / rz);
            if (norm.LengthSQ() > 1e-10f)
                norm.Normalize();
            else
                norm = Vector3f::UNIT_Z;
            Vector3f tan(-rx * st, ry * ct, 0.0f);
            if (tan.LengthSQ() > 1e-10f)
                tan.Normalize();
            else
                tan = Vector3f::UNIT_X;

            PushVertex(mesh, pos, norm, tan, 1.0f, u, v);
        }
    }

    const unsigned stride = slices + 1;
    for (unsigned i = 0; i < stacks; ++i)
    {
        for (unsigned j = 0; j < slices; ++j)
        {
            const auto a = static_cast<std::uint32_t>(i * stride + j);
            const auto b = a + 1;
            const auto c = a + stride + 1;
            const auto d = a + stride;
            PushQuad(mesh, a, b, c, d);
        }
    }
    return mesh;
}

ProceduralMeshData MakeCylinder(const Vector3f& size, unsigned segments)
{
    ProceduralMeshData mesh;
    const unsigned slices = std::clamp(segments, 6u, 128u);
    const float rx = (std::max)(0.001f, size.x) * 0.5f;
    const float ry = (std::max)(0.001f, size.y) * 0.5f;
    const float hz = (std::max)(0.001f, size.z) * 0.5f;

    // Side wall
    const auto sideBase = static_cast<std::uint32_t>(mesh.vertices.size());
    for (unsigned j = 0; j <= slices; ++j)
    {
        const float u = static_cast<float>(j) / static_cast<float>(slices);
        const float theta = u * kTwoPi;
        const float ct = std::cos(theta);
        const float st = std::sin(theta);

        Vector3f norm(ct / rx, st / ry, 0.0f);
        norm.Normalize();
        Vector3f tan(-rx * st, ry * ct, 0.0f);
        if (tan.LengthSQ() > 1e-10f)
            tan.Normalize();
        else
            tan = Vector3f::UNIT_X;

        PushVertex(mesh, {rx * ct, ry * st, -hz}, norm, tan, 1.0f, u, 0.0f);
        PushVertex(mesh, {rx * ct, ry * st,  hz}, norm, tan, 1.0f, u, 1.0f);
    }
    for (unsigned j = 0; j < slices; ++j)
    {
        const auto a = sideBase + j * 2;
        PushQuad(mesh, a, a + 2, a + 3, a + 1);
    }

    // Top cap (+Z)
    const auto topCenter = static_cast<std::uint32_t>(mesh.vertices.size());
    PushVertex(mesh, {0.0f, 0.0f, hz}, Vector3f::UNIT_Z, Vector3f::UNIT_X, 1.0f, 0.5f, 0.5f);
    for (unsigned j = 0; j <= slices; ++j)
    {
        const float theta = (static_cast<float>(j) / static_cast<float>(slices)) * kTwoPi;
        const float ct = std::cos(theta);
        const float st = std::sin(theta);
        PushVertex(mesh, {rx * ct, ry * st, hz}, Vector3f::UNIT_Z, Vector3f::UNIT_X, 1.0f,
            0.5f + 0.5f * ct, 0.5f + 0.5f * st);
    }
    for (unsigned j = 0; j < slices; ++j)
    {
        mesh.indices.push_back(topCenter);
        mesh.indices.push_back(topCenter + 1 + j);
        mesh.indices.push_back(topCenter + 2 + j);
    }

    // Bottom cap (-Z)
    const auto botCenter = static_cast<std::uint32_t>(mesh.vertices.size());
    PushVertex(mesh, {0.0f, 0.0f, -hz}, -Vector3f::UNIT_Z, Vector3f::UNIT_X, 1.0f, 0.5f, 0.5f);
    for (unsigned j = 0; j <= slices; ++j)
    {
        const float theta = (static_cast<float>(j) / static_cast<float>(slices)) * kTwoPi;
        const float ct = std::cos(theta);
        const float st = std::sin(theta);
        PushVertex(mesh, {rx * ct, ry * st, -hz}, -Vector3f::UNIT_Z, Vector3f::UNIT_X, 1.0f,
            0.5f + 0.5f * ct, 0.5f - 0.5f * st);
    }
    for (unsigned j = 0; j < slices; ++j)
    {
        mesh.indices.push_back(botCenter);
        mesh.indices.push_back(botCenter + 2 + j);
        mesh.indices.push_back(botCenter + 1 + j);
    }
    return mesh;
}

ProceduralMeshData MakeCone(const Vector3f& size, unsigned segments)
{
    ProceduralMeshData mesh;
    const unsigned slices = std::clamp(segments, 6u, 128u);
    const float rx = (std::max)(0.001f, size.x) * 0.5f;
    const float ry = (std::max)(0.001f, size.y) * 0.5f;
    const float h = (std::max)(0.001f, size.z);
    const float hz = h * 0.5f;

    const auto sideBase = static_cast<std::uint32_t>(mesh.vertices.size());
    for (unsigned j = 0; j <= slices; ++j)
    {
        const float u = static_cast<float>(j) / static_cast<float>(slices);
        const float theta = u * kTwoPi;
        const float ct = std::cos(theta);
        const float st = std::sin(theta);

        Vector3f norm(ct / rx, st / ry, 1.0f / h);
        norm.Normalize();
        Vector3f tan(-rx * st, ry * ct, 0.0f);
        if (tan.LengthSQ() > 1e-10f)
            tan.Normalize();
        else
            tan = Vector3f::UNIT_X;

        PushVertex(mesh, {rx * ct, ry * st, -hz}, norm, tan, 1.0f, u, 0.0f);
        PushVertex(mesh, {0.0f, 0.0f, hz}, norm, tan, 1.0f, u, 1.0f);
    }
    for (unsigned j = 0; j < slices; ++j)
    {
        const auto a = sideBase + j * 2;
        mesh.indices.push_back(a);
        mesh.indices.push_back(a + 2);
        mesh.indices.push_back(a + 1);
    }

    const auto botCenter = static_cast<std::uint32_t>(mesh.vertices.size());
    PushVertex(mesh, {0.0f, 0.0f, -hz}, -Vector3f::UNIT_Z, Vector3f::UNIT_X, 1.0f, 0.5f, 0.5f);
    for (unsigned j = 0; j <= slices; ++j)
    {
        const float theta = (static_cast<float>(j) / static_cast<float>(slices)) * kTwoPi;
        const float ct = std::cos(theta);
        const float st = std::sin(theta);
        PushVertex(mesh, {rx * ct, ry * st, -hz}, -Vector3f::UNIT_Z, Vector3f::UNIT_X, 1.0f,
            0.5f + 0.5f * ct, 0.5f - 0.5f * st);
    }
    for (unsigned j = 0; j < slices; ++j)
    {
        mesh.indices.push_back(botCenter);
        mesh.indices.push_back(botCenter + 2 + j);
        mesh.indices.push_back(botCenter + 1 + j);
    }
    return mesh;
}

} // namespace

ProceduralMeshData GenerateProceduralMesh(PrimitiveKind kind, const Vector3f& size, unsigned segments)
{
    switch (kind)
    {
    case PrimitiveKind::Box: return MakeBox(size);
    case PrimitiveKind::Sphere: return MakeSphere(size, segments);
    case PrimitiveKind::Plane: return MakePlane(size);
    case PrimitiveKind::Cylinder: return MakeCylinder(size, segments);
    case PrimitiveKind::Cone: return MakeCone(size, segments);
    }
    return MakeBox(size);
}

} // namespace Aurora
