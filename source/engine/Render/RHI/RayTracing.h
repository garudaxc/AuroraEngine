#pragma once

#include "Core/Types.h"
#include "Math/Matrix.h"

namespace Aurora
{

class CGPUGeometryBuffer;
class RayTracingBLAS;

struct RayTracingGeometryDesc
{
    const CGPUGeometryBuffer* geometry = nullptr;
    uint32 vertexStride = 0;
    uint32 positionOffset = 0;
    uint32 vertexCount = 0;
    uint32 firstIndex = 0;
    uint32 indexCount = 0;
    bool opaque = true;
    bool allowUpdate = false;
};

struct RayTracingInstanceDesc
{
    const RayTracingBLAS* blas = nullptr;
    Matrix4f worldTransform = Matrix4f::IDENTITY;
    uint32 instanceCustomIndex = 0;
    uint8 mask = 0xFF;
    bool forceOpaque = true;
};

class RayTracingBLAS
{
public:
    virtual ~RayTracingBLAS() = default;
};

class RayTracingTLAS
{
public:
    virtual ~RayTracingTLAS() = default;
};

} // namespace Aurora
