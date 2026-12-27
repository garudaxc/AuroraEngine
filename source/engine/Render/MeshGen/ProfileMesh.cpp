#include "Render/MeshGen/ProfileMesh.h"
#include "Render/MeshGen/Sdf2D.h"

#include <algorithm>
#include <cmath>

namespace Aurora::MeshGen
{
namespace
{
using Ring = std::vector<Vector3f>;
using Loop = std::vector<Vector2f>;
using Triangles = std::vector<std::array<std::uint32_t, 3>>;

bool Fail(std::string& error, const char* message)
{
    error = message;
    return false;
}

struct Builder
{
    RawTriangleMesh& mesh;
    std::uint16_t slot;
    float scale;

    std::uint32_t Vertex(const Vector3f& point, float u, float v)
    {
        mesh.positions.push_back(point);
        mesh.uvs.emplace_back(u / scale, v / scale);
        return static_cast<std::uint32_t>(mesh.positions.size() - 1);
    }

    void Quad(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d)
    {
        mesh.triangles.push_back({{a, b, c}, slot});
        mesh.triangles.push_back({{a, c, d}, slot});
    }

    void Cap(const Ring& ring, const Loop& uv, const Triangles& tris, bool bottom)
    {
        const auto offset = static_cast<std::uint32_t>(mesh.positions.size());
        for (size_t i = 0; i < ring.size(); ++i)
            Vertex(ring[i], uv[i].x, uv[i].y);
        for (auto t : tris)
        {
            if (bottom)
                std::swap(t[1], t[2]);
            for (auto& index : t)
                index += offset;
            mesh.triangles.push_back({t, slot});
        }
    }

    // Duplicate the seam for continuous UVs. Closed sweeps reuse the exact first ring.
    void Skin(const std::vector<Ring>& rings, bool closed)
    {
        const auto count = static_cast<std::uint32_t>(rings.front().size());
        std::vector<float> distance(count, 0);
        for (size_t r = 0; r < rings.size() + size_t(closed); ++r)
        {
            const auto& ring = rings[r % rings.size()];
            float u = 0;
            for (std::uint32_t i = 0; i <= count; ++i)
            {
                const auto j = i % count;
                if (r && i < count)
                    distance[j] += (ring[j] - rings[r - 1][j]).Length();
                if (i)
                    u += (ring[j] - ring[i - 1]).Length();
                const auto index = Vertex(ring[j], u, distance[j]);
                if (r && i)
                    Quad(index - count - 2, index - count - 1, index, index - 1);
            }
        }
    }
};

// Integer grid coordinates ensure adjoining patches compute exactly the same corner.
struct Cut
{
    float core, radial;
    float Uv(float bevel) const { return core + radial * bevel; }
};

Cut GridCut(int index, int steps, float extent)
{
    const int sign = index <= steps ? -1 : 1;
    const int step = index <= steps ? index - steps : index - steps - 1;
    return {sign * extent, steps ? float(step) / steps : 0.f};
}

void Box(Builder& b, Vector3f size, float bevel, int steps)
{
    const Vector3f axes[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const auto core = size * 0.5f - Vector3f::ONE * bevel;
    const int stride = 2 * steps + 2;
    for (int axis = 0; axis < 3; ++axis)
    {
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        for (float sign : {-1.f, 1.f})
        {
            const auto center = axes[axis] * (sign * core[axis]);
            for (int j = 0; j < stride; ++j)
                for (int i = 0; i < stride; ++i)
                {
                    const auto x = GridCut(i, steps, core[u]);
                    const auto y = GridCut(j, steps, core[v]);
                    const auto normal = axes[axis] * sign + axes[u] * (sign * x.radial) + axes[v] * y.radial;
                    const auto p =
                        center + axes[u] * (sign * x.core) + axes[v] * y.core + normal * (bevel / normal.Length());
                    const auto k = b.Vertex(p, x.Uv(bevel), y.Uv(bevel));
                    if (i && j)
                        b.Quad(k - stride - 1, k - stride, k, k - 1);
                }
        }
    }
}

double Orient(Vector2f a, Vector2f b, Vector2f c)
{
    return (double(b.x) - a.x) * (double(c.y) - a.y) - (double(b.y) - a.y) * (double(c.x) - a.x);
}

bool Intersect(Vector2f a, Vector2f b, Vector2f c, Vector2f d)
{
    for (int i = 0; i < 2; ++i)
        if ((std::max)(a[i], b[i]) < (std::min)(c[i], d[i]) || (std::max)(c[i], d[i]) < (std::min)(a[i], b[i]))
            return false;
    return Orient(a, b, c) * Orient(a, b, d) <= 0 && Orient(c, d, a) * Orient(c, d, b) <= 0;
}

bool ValidateLoop(const Loop& loop, std::string& error)
{
    const size_t n = loop.size();
    if (n < 3 || n > 256)
        return Fail(error, "section needs 3..256 points.");
    double area = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const auto& a = loop[i];
        const auto& b = loop[(i + 1) % n];
        if (!std::isfinite(a.x) || !std::isfinite(a.y) || (a - b).Length() < 1e-5f)
            return Fail(error, "invalid or repeated section point.");
        area += Orient(Vector2f::ZERO, a, b);
        for (size_t j = i + 2; j < n; ++j)
            if ((j + 1) % n != i && Intersect(a, b, loop[j], loop[(j + 1) % n]))
                return Fail(error, "self-intersecting section.");
    }
    return area > 1e-8 || Fail(error, "section must have positive area and counterclockwise winding.");
}

Vector3f Unit(Vector3f v) { return v * (1.f / v.Length()); }

bool SweepRings(const ProfileMeshParams& p, std::vector<Ring>& rings, std::string& error)
{
    const size_t n = p.path.size();
    std::vector<Vector3f> dirs, tangents, frames;
    std::vector<float> arc{0};
    for (size_t i = 1; i < n + size_t(p.closed); ++i)
    {
        auto d = p.path[i % n] - p.path[i - 1];
        if (!(d.Length() > 1e-5f) || !std::isfinite(d.Length()))
            return Fail(error, "invalid or repeated path point.");
        arc.push_back(arc.back() + d.Length());
        dirs.push_back(Unit(d));
    }
    for (size_t i = 0; i < n; ++i)
    {
        const auto incoming = dirs[i ? i - 1 : (p.closed ? n - 1 : 0)];
        const auto outgoing = dirs[(std::min)(i, dirs.size() - 1)];
        if ((incoming + outgoing).Length() < 1e-4f)
            return Fail(error, "path reverses direction.");
        tangents.push_back(Unit(incoming + outgoing));
    }

    // Minimal rotation between successive tangents, then distribute residual roll by arc length.
    auto t = tangents.front();
    auto axis = std::fabs(t.z) > 0.9f ? Vector3f(0, 1, 0) : Vector3f(0, 0, 1);
    frames.push_back(Unit(Vector3f::Cross(axis, t)));
    for (size_t i = 1; i < n + size_t(p.closed); ++i)
    {
        const auto next = tangents[i % n];
        const auto sum = t + next;
        const float denom = 1 + Vector3f::Dot(t, next);
        if (denom < 1e-5f)
            return Fail(error, "ambiguous sweep frame.");
        auto u = frames.back() - sum * (Vector3f::Dot(frames.back(), next) / denom);
        frames.push_back(Unit(u));
        t = next;
    }
    const float roll = p.closed ? std::atan2(Vector3f::Dot(t, Vector3f::Cross(frames.back(), frames[0])),
                                             Vector3f::Dot(frames.back(), frames[0]))
                                : 0.f;
    for (size_t i = 0; i < n; ++i)
    {
        const float angle = roll * arc[i] / arc.back();
        const auto u = frames[i] * std::cos(angle) + Vector3f::Cross(tangents[i], frames[i]) * std::sin(angle);
        const auto v = Vector3f::Cross(tangents[i], u);
        Ring ring;
        for (auto q : p.sections.front())
            ring.push_back(p.path[i] + u * q.x + v * q.y);
        rings.push_back(std::move(ring));
    }
    return true;
}
} // namespace

bool BuildProfileMesh(const ProfileMeshParams& p, const MeshEvalBudget& budget, RawTriangleMesh* output,
                      std::string& error)
{
    using Shape = ProfileShape;
    const auto fits = [&](size_t vertices, size_t triangles)
    {
        return (vertices <= budget.maxVertices && triangles <= budget.maxTriangles) ||
               Fail(error, "profile mesh exceeds geometry budget.");
    };
    if (!(p.uvWorldScale > 0) || p.slot.empty() || p.bevel < 0 || p.bevelSegments < 1 || p.bevelSegments > 16 ||
        p.segments < 1 || p.segments > 1024 || !(p.height > 0))
        return Fail(error, "invalid profile settings.");
    const int steps = p.bevel > 0 ? p.bevelSegments : 0;
    RawTriangleMesh mesh;
    Builder b{mesh, mesh.materials.Intern(p.slot), p.uvWorldScale};
    if (p.shape == Shape::Box)
    {
        if (!((std::min)({p.size.x, p.size.y, p.size.z}) > 2 * p.bevel))
            return Fail(error, "bevel must be smaller than every half extent.");
        const size_t side = 2 * steps + 2;
        if (!fits(6 * side * side, 12 * (side - 1) * (side - 1)))
            return false;
        if (output)
            Box(b, p.size, p.bevel, steps);
    }
    else if (p.shape == Shape::CorrugatedSheet)
    {
        // Open sheet in XZ. Each period starts and ends with a flat mounting strip.
        if (!(p.size.x > 0 && p.size.y > 0 && p.size.z > 0))
            return Fail(error, "sheet size must be positive.");
        const size_t count = 4 * p.segments + 2;
        if (!fits(2 * count, 2 * (count - 1)))
            return false;
        const float pitch = p.size.x / p.segments;
        float u = 0;
        Vector3f last = Vector3f::ZERO;
        for (size_t i = 0; output && i < count; ++i)
        {
            const float x = i == 0 ? 0.f : i == count - 1 ? p.size.x : (i - 0.5f) * pitch * 0.25f;
            const float y = i % 4 == 2 || i % 4 == 3 ? -p.size.y : 0.f;
            Vector3f q{x - 0.5f * p.size.x, y, -0.5f * p.size.z};
            if (i)
                u += (q - last).Length();
            last = q;
            auto j = b.Vertex(q, u, 0);
            q.z *= -1;
            b.Vertex(q, u, p.size.z);
            if (i)
                b.Quad(j - 2, j, j + 1, j - 1);
        }
    }
    else
    {
        std::vector<Ring> rings;
        Loop bottom, top;
        if (p.shape == Shape::Cylinder)
        {
            if (!(p.radius > p.bevel && p.height > 2 * p.bevel) || p.segments < 3 || p.segments > 256)
                return Fail(error, "invalid cylinder radius, bevel or segment count.");
            for (int end : {-1, 1})
                for (int i = 0; i <= steps; ++i)
                {
                    const float angle = steps ? (end < 0 ? steps - i : i) * kPi / (2 * steps) : 0.f;
                    const float z = end * (0.5f * p.height - p.bevel + p.bevel * std::sin(angle));
                    const float r = p.radius - p.bevel + p.bevel * std::cos(angle);
                    Ring ring;
                    for (int j = 0; j < p.segments; ++j)
                    {
                        const float a = kTwoPi * j / p.segments;
                        ring.emplace_back(r * std::cos(a), r * std::sin(a), z);
                    }
                    rings.push_back(std::move(ring));
                }
            for (auto q : rings.front())
                bottom.emplace_back(q.x, q.y);
            top = bottom;
        }
        else
        {
            const bool loft = p.shape == Shape::Loft;
            if (p.sections.empty() || (loft && (p.sections.size() < 2 || p.sections.size() != p.heights.size())))
                return Fail(error, "loft needs matching sections and heights.");
            bottom = p.sections.front();
            top = p.sections.back();
            for (const auto& section : p.sections)
            {
                if (section.size() != bottom.size())
                    return Fail(error, "section vertex counts must match.");
                if (!ValidateLoop(section, error))
                    return false;
            }
            if (p.shape == Shape::Sweep)
            {
                if (p.path.size() < (p.closed ? 3u : 2u) || p.path.size() > 4096)
                    return Fail(error, "sweep needs 2..4096 path points, at least 3 for a closed path.");
                if (!fits((p.path.size() + p.closed) * (bottom.size() + 1),
                          2 * (p.path.size() + p.closed - 1) * bottom.size()) ||
                    !SweepRings(p, rings, error))
                    return false;
            }
            else
            {
                for (size_t i = 0; i < (loft ? p.heights.size() : 2u); ++i)
                {
                    if (loft && i && !(p.heights[i] > p.heights[i - 1]))
                        return Fail(error, "loft heights must increase.");
                    const float z = loft ? p.heights[i] : (i ? 0.5f : -0.5f) * p.height;
                    Ring ring;
                    for (auto q : p.sections[loft ? i : 0])
                        ring.emplace_back(q.x, q.y, z);
                    rings.push_back(std::move(ring));
                }
            }
        }
        const size_t n = bottom.size(), rows = rings.size() + p.closed;
        const bool caps = p.caps && !p.closed;
        if (!fits(rows * (n + 1) + (caps ? 2 * n : 0), 2 * (rows - 1) * n + (caps ? 2 * (n - 2) : 0)))
            return false;
        Triangles start, finish;
        if (caps && (!TriangulateSimpleLoop(bottom, start) || !TriangulateSimpleLoop(top, finish)))
            return Fail(error, "cannot triangulate section cap.");
        if (output)
        {
            b.Skin(rings, p.closed);
            if (caps)
            {
                b.Cap(rings.front(), bottom, start, true);
                b.Cap(rings.back(), top, finish, false);
            }
        }
    }
    if (output)
        *output = std::move(mesh);
    return true;
}
} // namespace Aurora::MeshGen
