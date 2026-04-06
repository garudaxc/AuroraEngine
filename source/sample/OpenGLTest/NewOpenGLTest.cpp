// GaEngine10.cpp : 定义应用程序的入口点。
//
#include "Core/stdheader.h"
#include "Core/Application.h"
#include "Scene/Camera.h"
#include "Scene/Controller.h"
#include "System/Platform.h"
#include "Core/Log.h"
#include "Scene/CGeometry.h"
#include "Shader/Shader.h"
#include "Render/Renderer.h"
#include "Resource/Material.h"
#include "Resource/MaterialInstance.h"
#include "Resource/MaterialSystem.h"
#include "Scene/Mesh.h"
#include "Scene/Transform.h"

#include <memory>
#include <vector>

using namespace Aurora;

namespace
{

struct FrameViewUniforms
{
    Matrix4f matView;
    Matrix4f matProj;
};

FrameViewUniforms ComputeFrameViewUniforms(const Camera& cam, const RectSize& viewSize)
{
    FrameViewUniforms v;
    v.matView = cam.GetViewMatrix();
    const float aspect = cam.GetAspect();
    v.matProj = Matrix4f::PerspectiveFovRH(cam.GetFov(), aspect, cam.GetNearPlane(), cam.GetFarPlane());
    return v;
}

class OpenGLPNTTForwardDraw
{
public:
    bool Init()
    {
        if (GRenderDevice == nullptr)
        {
            return false;
        }

        m_material_ = MaterialSystem::Create("resource:shader/model_unlit.aurashader");
        if (m_material_ == nullptr)
        {
            if (GLog != nullptr)
            {
                GLog->Warning("OpenGLPNTTForwardDraw: MaterialSystem::Create failed.");
            }
            return false;
        }
        m_drawInstance_ = m_material_->CreateInstance();
        if (m_drawInstance_ == nullptr)
        {
            return false;
        }
        return true;
    }

    void Shutdown()
    {
        m_drawInstance_.reset();
        m_material_.reset();
    }

    void ApplyFrame(const Camera& cam, int32 fbW, int32 fbH)
    {
        if (m_material_ == nullptr || fbW <= 0 || fbH <= 0)
        {
            return;
        }

        const FrameViewUniforms view = ComputeFrameViewUniforms(cam, RectSize(fbW, fbH));
        m_material_->SetMatrix("mViewMatrix", view.matView);
        m_material_->SetMatrix("mProjectionMatrix", view.matProj);

        Vector3f lightDir(1.f, -1.f, 1.f);
        lightDir.Normalize();
        m_material_->SetFloat3("DirectionLightDirection0", lightDir);
        m_material_->SetFloat4("DirectionLightColor0", Vector4f(Color::WHITE.r, Color::WHITE.g, Color::WHITE.b, Color::WHITE.a));
    }

    void SetWorldMatrix(const Matrix4f& world)
    {
        if (m_drawInstance_ == nullptr)
        {
            return;
        }
        m_drawInstance_->SetMatrix("mWorldMatrix", world);
    }

    void DrawPNTTMesh(CGeometry* geometry, CGPUGeometryBuffer* gpuBuffer)
    {
        if (geometry == nullptr || gpuBuffer == nullptr || m_drawInstance_ == nullptr)
        {
            return;
        }

        GRenderDevice->BindMaterial(m_drawInstance_.get());

        const uint nElem = geometry->GetNumElement();
        for (uint e = 0; e < nElem; ++e)
        {
            const MeshElement& elem = geometry->mElements[e];
            RenderOperator op(gpuBuffer,
                              RenderOperator::PT_TRIANGLELIST,
                              0,
                              static_cast<uint>(elem.IndexStart),
                              elem.IndexCount,
                              CVertexFactoryPNTT::Instance);
            GRenderDevice->ExecuteOperator(op);
        }
    }

private:
    shared_ptr<Material> m_material_;
    shared_ptr<MaterialInstance> m_drawInstance_;
};

std::unique_ptr<CGeometry> CreateWorldTrianglePNTT()
{
    auto g = std::make_unique<CGeometry>(3, 1);

    uint32* idx = reinterpret_cast<uint32*>(g->AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT));
    idx[0] = 0;
    idx[1] = 1;
    idx[2] = 2;

    Vector3f* pos = reinterpret_cast<Vector3f*>(g->AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3));
    pos[0] = Vector3f(-0.35f, -0.25f, 0.f);
    pos[1] = Vector3f(0.35f, -0.25f, 0.f);
    pos[2] = Vector3f(0.f, 0.4f, 0.f);

    Vector3f* nrm = reinterpret_cast<Vector3f*>(g->AddStream(Vertex::USAGE_NORMAL, Vertex::TYPE_FLOAT3));
    nrm[0] = nrm[1] = nrm[2] = Vector3f(0.f, 0.f, 1.f);

    Vector4f* tan = reinterpret_cast<Vector4f*>(g->AddStream(Vertex::USAGE_TANGENT, Vertex::TYPE_FLOAT4));
    tan[0] = tan[1] = tan[2] = Vector4f(1.f, 0.f, 0.f, 1.f);

    Vector2f* uv = reinterpret_cast<Vector2f*>(g->AddStream(Vertex::USAGE_TEXCOORD, Vertex::TYPE_FLOAT2));
    uv[0] = Vector2f(0.f, 0.f);
    uv[1] = Vector2f(1.f, 0.f);
    uv[2] = Vector2f(0.5f, 1.f);

    return g;
}

}  // namespace

class OpenGLTest : public Application, public KeyEventListener, public MouseEventListener
{
public:
    OpenGLTest()
        : Application("OpenGLTest")
    {
    }

    ~OpenGLTest() override;

    RendererType GetPreferredRendererType() const override { return RendererType::OpenGL; }

    bool OnInitApp() override;

    void OnResizeFrameBuffer(int width, int height) override;
    void OnUpdate(float dt) override;
    void OnRender() override;

    void OnKeyEvent(const KeyEvent& event) override;
    void OnMouseEvent(const MouseEvent& event) override;

    CameraControllerUE cameraControl_;

    Camera camera_;

    CScreen* mMainScreen = nullptr;

    int32 frameBufferWidth = 0;
    int32 frameBufferHeight = 0;

    std::unique_ptr<CGeometry> m_demoTriangleGeom;
    CGPUGeometryBuffer* m_demoGpuBuffer = nullptr;

    CGeometry* m_gunGeometry = nullptr;
    CGPUGeometryBuffer* m_gunGpuBuffer = nullptr;
    Transform m_gunTransform;

    OpenGLPNTTForwardDraw m_forwardDraw;
};

OpenGLTest::~OpenGLTest()
{
    m_forwardDraw.Shutdown();
    delete m_demoGpuBuffer;
    m_demoGpuBuffer = nullptr;
    delete m_gunGpuBuffer;
    m_gunGpuBuffer = nullptr;
    m_demoTriangleGeom.reset();
}

bool OpenGLTest::OnInitApp()
{
    cameraControl_.SetMoveSpeed(5.f);
    mMainScreen = CPlatform::MainScreen;
    cameraControl_.ResetOrbitFromLookAt(Vector3f(0.f, -10.0f, 4.0f), Vector3f(0.0f, 0.0f, 0.0f), Vector3f::UNIT_Z);
    // camera_.SetLookAt(Vector3f(0.f, -10.0f, 4.0f), Vector3f(0.0f, 0.0f, 0.0f), Vector3f::UNIT_Z);

    camera_.SetFov(Mathf::PI / 4.0f);

    GEventDisPatcher->AddKeyEventListener(this);
    GEventDisPatcher->AddMouseEventListener(this);

    GEventDisPatcher->AddKeyEventListener(&cameraControl_);
    GEventDisPatcher->AddMouseEventListener(&cameraControl_);

    m_gunGeometry = GMeshManager.GetMesh("resource:Model/test.gltf");
    if (m_gunGeometry == nullptr)
    {
        GLog->Warning(
            "OpenGLTest: mesh \"resource:Model/test.gltf\" missing (place test.gltf and buffers under res/Model). "
            "Gun draw skipped until asset exists.");
    }
    else if (GRenderDevice != nullptr)
    {
        m_gunGpuBuffer = GRenderDevice->CreateGeometryBuffer(m_gunGeometry, CVertexFactoryPNTT::Instance);
        if (m_gunGpuBuffer == nullptr)
        {
            GLog->Warning("OpenGLTest: CreateGeometryBuffer failed for gun mesh.");
        }
    }
    m_gunTransform.Rotate(Quaternionf(Vector3f::UNIT_X, Mathf::PI));

    if (mMainScreen != nullptr)
    {
        RectSize sz = mMainScreen->GetSize();
        frameBufferWidth = sz.Width;
        frameBufferHeight = sz.Height;
    }
    
    camera_.SetAspect((float)frameBufferWidth / (float)frameBufferHeight);
    // camera_.SetAspect((float)height / width);

    m_demoTriangleGeom = CreateWorldTrianglePNTT();
    if (GRenderDevice != nullptr && m_demoTriangleGeom != nullptr)
    {
        m_demoGpuBuffer =
            GRenderDevice->CreateGeometryBuffer(m_demoTriangleGeom.get(), CVertexFactoryPNTT::Instance);
        if (m_demoGpuBuffer == nullptr)
        {
            GLog->Warning("OpenGLTest: CreateGeometryBuffer failed for demo triangle.");
        }
    }

    if (GRenderDevice != nullptr)
    {
        if (!m_forwardDraw.Init())
        {
            GLog->Warning(
                "OpenGLTest: forward PNTT material init failed (working dir should be Binaries; need "
                "../dev/data/shader/model_unlit.aurashader).");
        }
    }

    return true;
}

void OpenGLTest::OnResizeFrameBuffer(int width, int height)
{

}

void OpenGLTest::OnUpdate(float dt)
{
    cameraControl_.Tick(dt);
    cameraControl_.ApplyToCamera(camera_);
}

void OpenGLTest::OnRender()
{
    GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
                         Color(0.2f, 0.2f, 0.2f, 1.f));

    if (frameBufferWidth <= 0 || frameBufferHeight <= 0)
    {
        return;
    }

    GRenderDevice->SetViewport(0, 0, static_cast<uint>(frameBufferWidth), static_cast<uint>(frameBufferHeight));

    m_forwardDraw.ApplyFrame(camera_, frameBufferWidth, frameBufferHeight);

    if (m_demoGpuBuffer != nullptr && m_demoTriangleGeom != nullptr)
    {
        m_forwardDraw.SetWorldMatrix(Matrix4f::IDENTITY);
        m_forwardDraw.DrawPNTTMesh(m_demoTriangleGeom.get(), m_demoGpuBuffer);
    }

    if (m_gunGeometry != nullptr && m_gunGpuBuffer != nullptr)
    {
        m_forwardDraw.SetWorldMatrix(m_gunTransform.GetMatrix());
        m_forwardDraw.DrawPNTTMesh(m_gunGeometry, m_gunGpuBuffer);
    }

    GRenderDevice->BindGraphicsProgram(0);
}

void OpenGLTest::OnKeyEvent(const KeyEvent& event)
{
    (void)event;
}

void OpenGLTest::OnMouseEvent(const MouseEvent& event)
{
    (void)event;
}

OpenGLTest app;
