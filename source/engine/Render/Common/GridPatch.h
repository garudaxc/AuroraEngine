#pragma once

#include "Render/RHI/Renderer.h"

namespace Aurora
{
// Shared unit XY patch. Per-instance transforms and seam morphing live in the vertex shader.
inline std::unique_ptr<CGPUGeometryBuffer> CreateGridPatch(uint32 g)
{
    const uint32 vertsPerRow = g + 1u;
    const uint32 vertCount = vertsPerRow * vertsPerRow;
    const uint32 triCount = g * g * 2u;

    CGeometry geom(vertCount, triCount);
    auto* uvStream = reinterpret_cast<float*>(geom.AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2));
    const float invG = 1.0f / static_cast<float>(g);
    for (uint32 y = 0; y < vertsPerRow; ++y)
    {
        for (uint32 x = 0; x < vertsPerRow; ++x)
        {
            const size_t idx = (static_cast<size_t>(y) * vertsPerRow + x) * 2u;
            uvStream[idx + 0] = static_cast<float>(x) * invG;
            uvStream[idx + 1] = static_cast<float>(y) * invG;
        }
    }

    auto* idxStream = reinterpret_cast<uint32*>(geom.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT));
    size_t cursor = 0;
    for (uint32 y = 0; y < g; ++y)
    {
        for (uint32 x = 0; x < g; ++x)
        {
            const uint32 i00 = y * vertsPerRow + x;
            const uint32 i10 = i00 + 1u;
            const uint32 i01 = i00 + vertsPerRow;
            const uint32 i11 = i01 + 1u;
            // CCW top-facing winding (+Z normal)
            idxStream[cursor++] = i00;
            idxStream[cursor++] = i10;
            idxStream[cursor++] = i11;
            idxStream[cursor++] = i00;
            idxStream[cursor++] = i11;
            idxStream[cursor++] = i01;
        }
    }

    CVertexFactory meshVf;
    meshVf.AddVertexLayout({Vertex::TYPE_FLOAT2, Vertex::USAGE_TEXCOORD, 0, 0, 0});
    meshVf.mStride = sizeof(float) * 2u;

    return GRenderDevice->CreateGeometryBuffer(&geom, &meshVf, GeometryBufferDesc{false, false});
}
} // namespace Aurora
