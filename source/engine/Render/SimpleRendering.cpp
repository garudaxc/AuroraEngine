#include "Core/stdheader.h"
#include "Render/SimpleRendering.h"
#include "Render/Renderer.h"
#include "Resource/FileSystem.h"
#include "Resource/Texture.h"
#include "Render/RenderState.h"
#include "Render/HelperDraw.h"
#include "Shader/Shader.h"
#include "Scene/Camera.h"
#include "Scene/CGeometry.h"

namespace Aurora
{

struct DirectionalLightInfo
{
    Vector3f Direction = Vector3f::UNIT_X;
    uint32 Flag = 0;
    Color LightColor = Color::WHITE;
};

struct PointLightInfo
{
    Vector3f Position = Vector3f::UNIT_X;
    uint32 Flag = 0;
    Color LightColor = Color::WHITE;
};

ModelShaderVS modelvs_;
ModelShaderPS modelps_;

RasterizerState<true> rasterState;

SimpleRendering GSimpleRendering;

Texture* pTexture = nullptr;

Texture* TextureEnvCube = nullptr;

CViewShaderParameterBuffer ViewShaderParameter;

void InitRandomSampleing();

ViewUniforms SimpleRendering::MakeViewUniforms(const Camera& cam, const RectSize& viewSize)
{
    ViewUniforms v;
    v.matView = cam.Transform_.Inverse().GetMatrix();
    const float aspect = viewSize.Height > 0 ? viewSize.Width / static_cast<float>(viewSize.Height) : cam.GetAspect();
    v.matProj = Matrix4f::PerspectiveFovRH(cam.GetFov(), aspect, cam.GetNearPlane(), cam.GetFarPlane());
    v.matViewProj = v.matView * v.matProj;
    v.fNearPlane = cam.GetNearPlane();
    v.fFarPlane = cam.GetFarPlane();
    return v;
}

    
void SimpleRendering::Initialize()
{
    BaseShader glTestShader;
    bool Result =
        glTestShader.LoadShaderFromFile(BaseShader::VERTEX_SHADER, "../dev/data/shader/shader330.vert");
    assert(Result);

    Result = ViewShaderParameter.CreateDeviceObject();
    assert(Result);

    // HelperDraw.Init();

    modelvs_.Initialize();
    modelps_.Initialize();
    rasterState.CreateDeviceObject();

    pTexture = GTextureManager.GetTexture("resource:Model/T_White_GrenadeLauncher_D.TGA");
    TextureEnvCube = GTextureManager.GetTexture("resource:sky_cube_mipmap.dds");

    InitRandomSampleing();
}

void SimpleRendering::Render(const ViewUniforms& view, const DrawItem* items, size_t count, bool clearFramebuffer)
{
    if (clearFramebuffer)
    {
        GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
                             Color(0.2f, 0.2f, 0.2f, 0.2f));
    }

    ViewShaderParameter.mViewMatrix = view.matView;
    ViewShaderParameter.mViewMatrixInverse = view.matView.Inverse();
    ViewShaderParameter.mProjectionMatrix = view.matProj;
    ViewShaderParameter.mViewProjectionMatrix = view.matViewProj;
    ViewShaderParameter.Commit();

    Vector3f lightDir = {1.f, -1.f, 1.f};
    lightDir.Normalize();
    ViewShaderParameter.DirectionLightDirection0 = lightDir;

    modelvs_.BindShader();
    modelps_.BindShader();
    rasterState.BindToDevice();

    if (items == nullptr || count == 0)
    {
        return;
    }

    for (size_t i = 0; i < count; ++i)
    {
        const DrawItem& di = items[i];
        if (di.geometry == nullptr || di.gpuBuffer == nullptr)
        {
            continue;
        }

        modelvs_.mWorldMatrix = di.world;
        modelvs_.CommitShaderParameter();
        modelps_.CommitShaderParameter();

        const uint nElem = di.geometry->GetNumElement();
        for (uint e = 0; e < nElem; ++e)
        {
            const MeshElement& elem = di.geometry->mElements[e];
            RenderOperator op(di.gpuBuffer,
                              RenderOperator::PT_TRIANGLELIST,
                              0,
                              static_cast<uint>(elem.IndexStart),
                              elem.IndexCount,
                              CVertexFactoryPNTT::Instance);
            GRenderDevice->ExecuteOperator(op);
        }
    }
}

void SimpleRendering::Render(const ViewUniforms& view, const std::vector<DrawItem>& items, bool clearFramebuffer)
{
    Render(view, items.empty() ? nullptr : items.data(), items.size(), clearFramebuffer);
}

float HammersleySample[2048];

void InitRandomSampleing()
{
}

}  // namespace Aurora
