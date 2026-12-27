#pragma once
#include "MeshGenTypes.h"
namespace Aurora::MeshGen
{
struct RefineOptions
{
    enum class Selection
    {
        All,
        Crease,
        Mask,
        Bounds,
        Boundary
    };
    Selection selection = Selection::All;
    unsigned channel = AxisMask;
    float threshold = 0.5f, angleDeg = 30, maxEdge = 0;
    int iterations = 1;
    Vector3f lower = Vector3f::ZERO, upper = Vector3f::ZERO;
};
// Linear subdivision keeps the original surface and does not rebake masks.
bool RefineMesh(const RawTriangleMesh& source, const RefineOptions& options, const MeshEvalBudget& budget,
                RawTriangleMesh& result, std::string& error);
} // namespace Aurora::MeshGen
