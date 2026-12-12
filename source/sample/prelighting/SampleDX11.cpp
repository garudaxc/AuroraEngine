#include "Core/Application.h"
#include "Core/Log.h"
#include "Render/Renderer.h"
#include "Shader/Shader.h"

#include <cstring>
#include <memory>

namespace Aurora
{
namespace
{

constexpr char TriangleVS[] = R"(
float4 Main(float4 position : SV_POSITION) : SV_POSITION
{
    return position;
}
)";

constexpr char TrianglePS[] = R"(
float4 Main() : SV_TARGET
{
    return float4(0.20, 0.78, 0.93, 1.0);
}
)";

class TriangleVertexFactory : public CVertexFactory
{
public:
    TriangleVertexFactory()
    {
        AddVertexLayout({Vertex::TYPE_FLOAT3, Vertex::USAGE_POSITION, 0});
        mStride = CalcVertexStride();
    }
};

class SampleDX11 : public Application
{
public:
    SampleDX11() : Application("SampleDX11") {}

    bool OnInitApp() override
    {
        if (IRenderDevice::GetActiveType() != RendererType::DirectX11)
        {
            GLog->Error("SampleDX11 requires the DirectX 11 renderer.");
            return false;
        }

        vertexShader_.reset(GRenderDevice->CreateGPUShaderObject(
            {BaseShader::VERTEX_SHADER, "SampleDX11/triangle.vs", TriangleVS}, nullptr));
        pixelShader_.reset(GRenderDevice->CreateGPUShaderObject(
            {BaseShader::PIXEL_SHADER, "SampleDX11/triangle.ps", TrianglePS}, nullptr));
        if (!vertexShader_ || !pixelShader_)
        {
            return false;
        }

        constexpr float positions[][3] = {
            {0.0f, 0.65f, 0.5f},
            {0.65f, -0.55f, 0.5f},
            {-0.65f, -0.55f, 0.5f},
        };
        constexpr uint32 indices[] = {0, 1, 2};
        CGeometry triangle(3, 1);
        std::memcpy(triangle.AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3), positions, sizeof(positions));
        std::memcpy(triangle.AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT), indices, sizeof(indices));

        geometry_.reset(GRenderDevice->CreateGeometryBuffer(&triangle, &vertexFactory_));
        return geometry_ != nullptr;
    }

    void OnRender() override
    {
        GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
                            Color(0.05f, 0.08f, 0.13f, 1.0f));
        GRenderDevice->BindVertexShader(vertexShader_.get());
        GRenderDevice->BindPixelShader(pixelShader_.get());
        GRenderDevice->ExecuteOperator(
            RenderOperator(geometry_.get(), RenderOperator::PT_TRIANGLELIST, 0, 0, 3, &vertexFactory_));
    }

    void OnShutdownApp() override
    {
        geometry_.reset();
        pixelShader_.reset();
        vertexShader_.reset();
    }

private:
    TriangleVertexFactory vertexFactory_;
    std::unique_ptr<GPUShaderObject> vertexShader_;
    std::unique_ptr<GPUShaderObject> pixelShader_;
    std::unique_ptr<CGPUGeometryBuffer> geometry_;
};

SampleDX11 sample;

} // namespace
} // namespace Aurora
