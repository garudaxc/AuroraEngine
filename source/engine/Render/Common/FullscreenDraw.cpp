#include "Core/stdheader.h"
#include "Render/Common/FullscreenDraw.h"
#include "Scene/CGeometry.h"

#include <cstring>

namespace Aurora
{

bool FullscreenTriangle::Create(std::string& error)
{
    factory.AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
    factory.mStride = 3 * sizeof(float);
    const float positions[] = {-1, -1, 0, -1, 3, 0, 3, -1, 0};
    const uint32_t indices[] = {0, 1, 2};
    CGeometry triangle(3, 1);
    std::memcpy(triangle.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), positions, sizeof(positions));
    std::memcpy(triangle.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), indices, sizeof(indices));
    geometry = GRenderDevice->CreateGeometryBuffer(&triangle, &factory, GeometryBufferDesc{true, false});
    if (!geometry)
        error = "Could not create the fullscreen triangle.";
    return geometry != nullptr;
}

bool FullscreenProgram::Create(IShaderAssetLibrary& assets, const char* id, const FullscreenTriangle& triangle,
    std::string& error)
{
    auto asset = assets.Load(id, error);
    if (!asset)
        return false;
    if (asset->pass != FullscreenPass)
    {
        error = asset->id + ": expected a Fullscreen pass.";
        return false;
    }
    if (!program.Create(std::move(asset), error))
        return false;
    if (!program.Prepare(triangle.factory))
    {
        error = std::string(id) + ": incompatible fullscreen vertex layout.";
        return false;
    }
    view = program.MakeParameters(ShaderScope::View);
    material = program.MakeParameters(ShaderScope::Material);
    object = program.MakeParameters(ShaderScope::Draw);
    return true;
}

bool FullscreenProgram::Draw(FullscreenTriangle& triangle)
{
    constexpr RasterizerDesc rasterizer{false, CullMode::None, FillMode::Solid};
    const RenderOperator draw(triangle.geometry.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &triangle.factory);
    return GRenderDevice->SetRasterizerState(rasterizer) && program.Draw(draw, view, material, object);
}

} // namespace Aurora
