#pragma once

#include "Core/Types.h"
#include "Math/Matrix.h"
#include <vector>

namespace Aurora
{

class Camera;
class CGeometry;
class CGPUGeometryBuffer;

struct ViewUniforms
{
    Matrix4f matView;
    Matrix4f matProj;
    Matrix4f matViewProj;
    float fNearPlane = 1.f;
    float fFarPlane = 1000.f;
};

struct DrawItem
{
    Matrix4f world;
    CGeometry* geometry = nullptr;
    CGPUGeometryBuffer* gpuBuffer = nullptr;
};

class SimpleRendering
{
public:
    static ViewUniforms MakeViewUniforms(const Camera& cam, const RectSize& viewSize);

    void Initialize();
    void Render(const ViewUniforms& view, const DrawItem* items, size_t count, bool clearFramebuffer = true);
    void Render(const ViewUniforms& view, const std::vector<DrawItem>& items, bool clearFramebuffer = true);
};

extern SimpleRendering GSimpleRendering;

}  // namespace Aurora
