#include "Render/MeshGen/DualContouring.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>

namespace Aurora::MeshGen
{
namespace
{

constexpr int kBlockSize = 8;

inline std::uint64_t PackCoord(std::uint32_t x, std::uint32_t y, std::uint32_t z)
{
    return (static_cast<std::uint64_t>(z) << 40) |
        (static_cast<std::uint64_t>(y) << 20) |
        static_cast<std::uint64_t>(x);
}

inline Vector3f TetrahedronNormal(const Sdf3DNode& sdf, const Vector3f& p, float h)
{
    // Exact 4-sample tetrahedral gradient (cheaper and cleaner than 6-sample central diff).
    const float d0 = sdf.Eval(p + Vector3f( h, -h, -h)).dist;
    const float d1 = sdf.Eval(p + Vector3f(-h, -h,  h)).dist;
    const float d2 = sdf.Eval(p + Vector3f(-h,  h, -h)).dist;
    const float d3 = sdf.Eval(p + Vector3f( h,  h,  h)).dist;
    Vector3f g(d0 - d1 - d2 + d3, -d0 - d1 + d2 + d3, -d0 + d1 - d2 + d3);
    const float lenSq = g.LengthSQ();
    if (lenSq > 1e-16f && std::isfinite(lenSq))
        return g * (1.0f / std::sqrt(lenSq));
    return Vector3f::UNIT_Z;
}

// Solves symmetric 3x3 linear system (A + lambda*I) * (x - mass) = b - A*mass.
Vector3f SolveQef3x3(const double ata[3][3], const double atb[3],
    const Vector3f& mass, const Vector3f& cellMin, const Vector3f& cellMax, float sharpness)
{
    const double t = std::clamp(static_cast<double>(sharpness), 0.0, 1.0);
    // Log-interpolated Tikhonov regularization: 0.2 (smooth) -> 1e-4 (sharp corners).
    const double lambda = std::pow(10.0, -0.7 - 3.3 * t);
    double m[3][3]{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m[r][c] = ata[r][c] + (r == c ? lambda : 0.0);

    const double mp[3] = {mass.x, mass.y, mass.z};
    double rhs[3]{};
    for (int r = 0; r < 3; ++r)
        rhs[r] = atb[r] - (ata[r][0] * mp[0] + ata[r][1] * mp[1] + ata[r][2] * mp[2]);

    // Exact cofactor inverse of 3x3 SPD matrix.
    const double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1];
    const double c01 = -(m[1][0] * m[2][2] - m[1][2] * m[2][0]);
    const double c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    const double det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    if (std::fabs(det) < 1e-18 || !std::isfinite(det))
        return mass;

    const double c11 = m[0][0] * m[2][2] - m[0][2] * m[2][0];
    const double c12 = -(m[0][0] * m[2][1] - m[0][1] * m[2][0]);
    const double c22 = m[0][0] * m[1][1] - m[0][1] * m[1][0];
    const double invDet = 1.0 / det;

    const double dx = (c00 * rhs[0] + c01 * rhs[1] + c02 * rhs[2]) * invDet;
    const double dy = (c01 * rhs[0] + c11 * rhs[1] + c12 * rhs[2]) * invDet;
    const double dz = (c02 * rhs[0] + c12 * rhs[1] + c22 * rhs[2]) * invDet;

    Vector3f x(static_cast<float>(mp[0] + dx), static_cast<float>(mp[1] + dy), static_cast<float>(mp[2] + dz));
    if (!std::isfinite(x.x) || !std::isfinite(x.y) || !std::isfinite(x.z))
        return mass;
    x.x = std::clamp(x.x, cellMin.x, cellMax.x);
    x.y = std::clamp(x.y, cellMin.y, cellMax.y);
    x.z = std::clamp(x.z, cellMin.z, cellMax.z);
    return x;
}

struct CellAccum
{
    double ata[3][3]{};
    double atb[3]{};
    Vector3f sumPos = Vector3f::ZERO;
    Vector3f sumNormal = Vector3f::ZERO;
    int count = 0;
    std::uint32_t vertIndex = 0;

    void AddPlane(const Vector3f& p, const Vector3f& n)
    {
        const double nx = n.x, ny = n.y, nz = n.z;
        const double d = nx * p.x + ny * p.y + nz * p.z;
        ata[0][0] += nx * nx; ata[0][1] += nx * ny; ata[0][2] += nx * nz;
        ata[1][0] += ny * nx; ata[1][1] += ny * ny; ata[1][2] += ny * nz;
        ata[2][0] += nz * nx; ata[2][1] += nz * ny; ata[2][2] += nz * nz;
        atb[0] += nx * d;
        atb[1] += ny * d;
        atb[2] += nz * d;
        sumPos += p;
        sumNormal += n;
        ++count;
    }
};

struct SignChangeEdge
{
    std::uint32_t x, y, z;
    int axis;          // 0=X, 1=Y, 2=Z
    bool negToPos;     // true if f(x,y,z) < 0 && f(neighbor) >= 0
    std::uint16_t matId;
};

} // namespace

bool ExtractSdfDualContouring(const Sdf3DNode& sdf,
    const MaterialSlotTable& slotTable,
    const DualContouringParams& params,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error)
{
    outMesh.Clear();
    outMesh.materials = slotTable;

    const std::uint32_t nx = params.resX;
    const std::uint32_t ny = params.resY;
    const std::uint32_t nz = params.resZ;
    if (nx < 8 || ny < 8 || nz < 8 ||
        nx > budget.maxVoxelAxis || ny > budget.maxVoxelAxis || nz > budget.maxVoxelAxis)
    {
        error = "ExtractSdfDualContouring: voxel resolution must be in [8, maxVoxelAxis].";
        return false;
    }

    AABB box;
    if (params.bounds && IsValidAabb3(*params.bounds))
    {
        box = *params.bounds;
    }
    else
    {
        box = sdf.EstimateBounds();
        if (!IsValidAabb3(box))
        {
            error = "ExtractSdfDualContouring: cannot infer bounds for unbounded SDF; specify explicit 'bounds'.";
            return false;
        }
        const Vector3f sz = box.vMax - box.vMin;
        const float maxDim = (std::max)((std::max)(sz.x, sz.y), sz.z);
        const float pad = (std::max)(0.05f, maxDim / static_cast<float>((std::min)((std::min)(nx, ny), nz)) * 2.5f);
        box = ExpandAabb3(box, pad);
    }

    const Vector3f size = box.vMax - box.vMin;
    if (size.x <= 1e-5f || size.y <= 1e-5f || size.z <= 1e-5f)
    {
        error = "ExtractSdfDualContouring: degenerate bounds.";
        return false;
    }
    const Vector3f cell(
        size.x / static_cast<float>(nx),
        size.y / static_cast<float>(ny),
        size.z / static_cast<float>(nz));
    const float cellDiag = cell.Length();
    const float gradEps = (std::max)(1e-5f, (std::min)((std::min)(cell.x, cell.y), cell.z) * 0.02f);
    const float lip = (std::max)(1.0f, sdf.Lipschitz());
    const int refinements = std::clamp(params.binaryRefinements, 1, 12);

    // Stage 1: Coarse 8x8x8 block culling using conservative Lipschitz bound.
    const std::uint32_t bxCount = (nx + kBlockSize - 1) / kBlockSize;
    const std::uint32_t byCount = (ny + kBlockSize - 1) / kBlockSize;
    const std::uint32_t bzCount = (nz + kBlockSize - 1) / kBlockSize;
    const float blockHalfDiag = 0.5f * static_cast<float>(kBlockSize) * cellDiag;
    const float cullMargin = blockHalfDiag * lip + cellDiag * 2.0f;

    std::unordered_map<std::uint64_t, SdfSample> corners;
    auto evalCorner = [&](std::uint32_t x, std::uint32_t y, std::uint32_t z) -> SdfSample {
        const std::uint64_t key = PackCoord(x, y, z);
        if (const auto it = corners.find(key); it != corners.end())
            return it->second;
        const Vector3f p(
            box.vMin.x + static_cast<float>(x) * cell.x,
            box.vMin.y + static_cast<float>(y) * cell.y,
            box.vMin.z + static_cast<float>(z) * cell.z);
        SdfSample s = sdf.Eval(p);
        s.dist = ClampFinite(s.dist, 1e6f);
        corners.emplace(key, s);
        return s;
    };

    auto refineZero = [&](const Vector3f& a, float fa, const Vector3f& b, float fb) -> std::pair<Vector3f, std::uint16_t> {
        Vector3f lo = a, hi = b;
        float flo = fa;
        const float denom = fa - fb;
        const float t = std::fabs(denom) > 1e-12f ? std::clamp(fa / denom, 0.0f, 1.0f) : 0.5f;
        Vector3f mid = lo + (hi - lo) * t;
        std::uint16_t mat = 0;
        for (int it = 0; it < refinements; ++it)
        {
            const SdfSample s = sdf.Eval(mid);
            mat = s.matId;
            if ((s.dist < 0.0f) == (flo < 0.0f))
            {
                lo = mid;
                flo = s.dist;
            }
            else
            {
                hi = mid;
            }
            mid = (lo + hi) * 0.5f;
        }
        const SdfSample finalS = sdf.Eval(mid);
        return {mid, finalS.matId != 0 ? finalS.matId : mat};
    };

    std::unordered_map<std::uint64_t, CellAccum> cells;
    std::vector<SignChangeEdge> edges;
    std::unordered_map<std::uint64_t, bool> visitedEdges;

    auto processEdge = [&](std::uint32_t x, std::uint32_t y, std::uint32_t z, int axis) {
        const std::uint32_t x1 = x + (axis == 0 ? 1u : 0u);
        const std::uint32_t y1 = y + (axis == 1 ? 1u : 0u);
        const std::uint32_t z1 = z + (axis == 2 ? 1u : 0u);
        if (x1 > nx || y1 > ny || z1 > nz)
            return;
        const std::uint64_t edgeKey = (PackCoord(x, y, z) << 2) | static_cast<std::uint64_t>(axis);
        if (!visitedEdges.emplace(edgeKey, true).second)
            return;

        const SdfSample s0 = evalCorner(x, y, z);
        const SdfSample s1 = evalCorner(x1, y1, z1);
        const bool neg0 = s0.dist < 0.0f;
        const bool neg1 = s1.dist < 0.0f;
        if (neg0 == neg1)
            return;

        const Vector3f p0(
            box.vMin.x + static_cast<float>(x) * cell.x,
            box.vMin.y + static_cast<float>(y) * cell.y,
            box.vMin.z + static_cast<float>(z) * cell.z);
        const Vector3f p1(
            box.vMin.x + static_cast<float>(x1) * cell.x,
            box.vMin.y + static_cast<float>(y1) * cell.y,
            box.vMin.z + static_cast<float>(z1) * cell.z);
        const auto [hit, hitMat] = refineZero(p0, s0.dist, p1, s1.dist);
        const Vector3f nrm = TetrahedronNormal(sdf, hit, gradEps);
        const std::uint16_t matId = neg0 ? (s0.matId != 0 ? s0.matId : hitMat) : (s1.matId != 0 ? s1.matId : hitMat);

        // Contribute intersection plane to all up-to-4 incident voxel cells.
        const int a1 = (axis + 1) % 3;
        const int a2 = (axis + 2) % 3;
        const std::uint32_t dims[3] = {nx, ny, nz};
        for (int o1 = -1; o1 <= 0; ++o1)
        {
            for (int o2 = -1; o2 <= 0; ++o2)
            {
                std::int64_t cc[3] = {static_cast<std::int64_t>(x), static_cast<std::int64_t>(y), static_cast<std::int64_t>(z)};
                cc[a1] += o1;
                cc[a2] += o2;
                if (cc[0] < 0 || cc[1] < 0 || cc[2] < 0 ||
                    cc[0] >= static_cast<std::int64_t>(dims[0]) ||
                    cc[1] >= static_cast<std::int64_t>(dims[1]) ||
                    cc[2] >= static_cast<std::int64_t>(dims[2]))
                {
                    continue;
                }
                const std::uint64_t ck = PackCoord(
                    static_cast<std::uint32_t>(cc[0]),
                    static_cast<std::uint32_t>(cc[1]),
                    static_cast<std::uint32_t>(cc[2]));
                cells[ck].AddPlane(hit, nrm);
            }
        }

        // Only emit quads for interior edges whose 4 incident cells all exist.
        if ((axis == 0 && y > 0 && y < ny && z > 0 && z < nz) ||
            (axis == 1 && x > 0 && x < nx && z > 0 && z < nz) ||
            (axis == 2 && x > 0 && x < nx && y > 0 && y < ny))
        {
            edges.push_back({x, y, z, axis, neg0, matId});
        }
    };

    std::size_t activeCellsBudgetCount = 0;
    for (std::uint32_t bz = 0; bz < bzCount; ++bz)
    {
        for (std::uint32_t by = 0; by < byCount; ++by)
        {
            for (std::uint32_t bx = 0; bx < bxCount; ++bx)
            {
                const std::uint32_t x0 = bx * kBlockSize;
                const std::uint32_t y0 = by * kBlockSize;
                const std::uint32_t z0 = bz * kBlockSize;
                const std::uint32_t x1 = (std::min)(nx, x0 + kBlockSize);
                const std::uint32_t y1 = (std::min)(ny, y0 + kBlockSize);
                const std::uint32_t z1 = (std::min)(nz, z0 + kBlockSize);

                if (params.useBlockCulling)
                {
                    const Vector3f center(
                        box.vMin.x + 0.5f * static_cast<float>(x0 + x1) * cell.x,
                        box.vMin.y + 0.5f * static_cast<float>(y0 + y1) * cell.y,
                        box.vMin.z + 0.5f * static_cast<float>(z0 + z1) * cell.z);
                    if (std::fabs(sdf.Eval(center).dist) > cullMargin)
                        continue;
                }

                for (std::uint32_t z = z0; z <= z1; ++z)
                {
                    for (std::uint32_t y = y0; y <= y1; ++y)
                    {
                        for (std::uint32_t x = x0; x <= x1; ++x)
                        {
                            if (x < x1) processEdge(x, y, z, 0);
                            if (y < y1) processEdge(x, y, z, 1);
                            if (z < z1) processEdge(x, y, z, 2);
                        }
                    }
                }
                activeCellsBudgetCount = cells.size();
                if (activeCellsBudgetCount > budget.maxActiveCells)
                {
                    error = "ExtractSdfDualContouring: active surface cells exceeded budget.";
                    return false;
                }
            }
        }
    }

    if (cells.empty() || edges.empty())
    {
        error = "ExtractSdfDualContouring: SDF produced no surface crossings inside bounds.";
        return false;
    }

    // Stage 4: Solve QEF per active cell.
    outMesh.positions.reserve(cells.size());
    outMesh.normals.reserve(cells.size());
    outMesh.uvs.reserve(cells.size());
    const float uvScale = (std::max)(1e-4f, params.uvWorldScale);
    for (auto& [key, acc] : cells)
    {
        const std::uint32_t cx = static_cast<std::uint32_t>(key & 0xFFFFFull);
        const std::uint32_t cy = static_cast<std::uint32_t>((key >> 20) & 0xFFFFFull);
        const std::uint32_t cz = static_cast<std::uint32_t>((key >> 40) & 0xFFFFFull);
        const Vector3f cMin(
            box.vMin.x + static_cast<float>(cx) * cell.x,
            box.vMin.y + static_cast<float>(cy) * cell.y,
            box.vMin.z + static_cast<float>(cz) * cell.z);
        const Vector3f cMax = cMin + cell;
        const Vector3f mass = acc.sumPos * (1.0f / static_cast<float>((std::max)(1, acc.count)));
        const Vector3f pos = SolveQef3x3(acc.ata, acc.atb, mass, cMin, cMax, params.sharpness);
        Vector3f nrm = acc.sumNormal;
        if (nrm.LengthSQ() > 1e-10f)
            nrm.Normalize();
        else
            nrm = Vector3f::UNIT_Z;

        acc.vertIndex = static_cast<std::uint32_t>(outMesh.positions.size());
        outMesh.positions.push_back(pos);
        outMesh.normals.push_back(nrm);
        // Initial triplanar box UV (overridden cleanly if explicit uv_map follows).
        const float ax = std::fabs(nrm.x), ay = std::fabs(nrm.y), az = std::fabs(nrm.z);
        if (az >= ax && az >= ay)
            outMesh.uvs.push_back(Vector2f(pos.x / uvScale, pos.y / uvScale));
        else if (ax >= ay)
            outMesh.uvs.push_back(Vector2f(pos.y / uvScale, pos.z / uvScale));
        else
            outMesh.uvs.push_back(Vector2f(pos.x / uvScale, pos.z / uvScale));
    }

    if (outMesh.positions.size() > budget.maxVertices)
    {
        error = "ExtractSdfDualContouring: vertex count exceeded budget.";
        return false;
    }

    // Stage 5: Emit dual quads around each interior sign-change edge.
    outMesh.triangles.reserve(edges.size() * 2);
    for (const auto& e : edges)
    {
        std::uint64_t k0, k1, k2, k3;
        // Ordered so CCW winding (k0, k1, k2) produces normal pointing along +axis.
        if (e.axis == 0)
        {
            // +X normal -> cycle in YZ plane: (y-1,z-1), (y,z-1), (y,z), (y-1,z)
            k0 = PackCoord(e.x, e.y - 1, e.z - 1);
            k1 = PackCoord(e.x, e.y,     e.z - 1);
            k2 = PackCoord(e.x, e.y,     e.z);
            k3 = PackCoord(e.x, e.y - 1, e.z);
        }
        else if (e.axis == 1)
        {
            // +Y normal -> cycle in ZX plane: (x-1,z-1), (x-1,z), (x,z), (x,z-1)
            k0 = PackCoord(e.x - 1, e.y, e.z - 1);
            k1 = PackCoord(e.x - 1, e.y, e.z);
            k2 = PackCoord(e.x,     e.y, e.z);
            k3 = PackCoord(e.x,     e.y, e.z - 1);
        }
        else
        {
            // +Z normal -> cycle in XY plane: (x-1,y-1), (x,y-1), (x,y), (x-1,y)
            k0 = PackCoord(e.x - 1, e.y - 1, e.z);
            k1 = PackCoord(e.x,     e.y - 1, e.z);
            k2 = PackCoord(e.x,     e.y,     e.z);
            k3 = PackCoord(e.x - 1, e.y,     e.z);
        }
        auto it0 = cells.find(k0);
        auto it1 = cells.find(k1);
        auto it2 = cells.find(k2);
        auto it3 = cells.find(k3);
        if (it0 == cells.end() || it1 == cells.end() || it2 == cells.end() || it3 == cells.end())
            continue;
        const std::uint32_t v0 = it0->second.vertIndex;
        const std::uint32_t v1 = it1->second.vertIndex;
        const std::uint32_t v2 = it2->second.vertIndex;
        const std::uint32_t v3 = it3->second.vertIndex;

        // Flip winding if edge transitions from outside (+) to inside (-).
        const float d02 = (outMesh.positions[v0] - outMesh.positions[v2]).LengthSQ();
        const float d13 = (outMesh.positions[v1] - outMesh.positions[v3]).LengthSQ();
        const bool split02 = d02 <= d13;
        if (e.negToPos)
        {
            if (split02)
            {
                outMesh.triangles.push_back({{v0, v1, v2}, e.matId});
                outMesh.triangles.push_back({{v0, v2, v3}, e.matId});
            }
            else
            {
                outMesh.triangles.push_back({{v0, v1, v3}, e.matId});
                outMesh.triangles.push_back({{v1, v2, v3}, e.matId});
            }
        }
        else
        {
            if (split02)
            {
                outMesh.triangles.push_back({{v0, v2, v1}, e.matId});
                outMesh.triangles.push_back({{v0, v3, v2}, e.matId});
            }
            else
            {
                outMesh.triangles.push_back({{v0, v3, v1}, e.matId});
                outMesh.triangles.push_back({{v1, v3, v2}, e.matId});
            }
        }
    }

    if (outMesh.triangles.size() > budget.maxTriangles)
    {
        error = "ExtractSdfDualContouring: triangle count exceeded budget.";
        return false;
    }
    return !outMesh.triangles.empty();
}

} // namespace Aurora::MeshGen
