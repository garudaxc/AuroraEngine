#pragma once

#include "Render/MeshGen/MeshGenTypes.h"
#include "Render/MeshGen/Sdf3D.h"

#include <cstdint>
#include <optional>
#include <string>

namespace Aurora::MeshGen
{

struct DualContouringParams
{
    std::optional<AABB> bounds; // Auto-estimated from SDF when omitted.
    std::uint32_t resX = 48;
    std::uint32_t resY = 48;
    std::uint32_t resZ = 48;
    float sharpness = 0.9f;     // [0..1] QEF regularization: higher snaps tighter to sharp edges.
    float uvWorldScale = 1.0f;
    bool useBlockCulling = true;
    int binaryRefinements = 6;
};

bool ExtractSdfDualContouring(const Sdf3DNode& sdf,
    const MaterialSlotTable& slotTable,
    const DualContouringParams& params,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error);

} // namespace Aurora::MeshGen
