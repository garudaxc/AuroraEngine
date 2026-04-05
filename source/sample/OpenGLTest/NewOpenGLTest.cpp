// GaEngine10.cpp : 定义应用程序的入口点。
//
#include "Core/stdheader.h"
#include "Core/Application.h"
#include "Scene/Camera.h"
#include "Scene/Controller.h"
#include "Render/SimpleRendering.h"
#include "System/Platform.h"
#include "Core/Log.h"
#include "Scene/CGeometry.h"
#include "Shader/Shader.h"
#include "Render/Renderer.h"
#include "Shader/ShaderSystem/AuroraShaderLoader.h"
#include "OpenGL/OpenGLShaderLibrary.h"
#include "OpenGL/glad.h"
#include "Scene/Mesh.h"
#include "Scene/Transform.h"

#include <memory>
#include <vector>

using namespace Aurora;

namespace
{

std::unique_ptr<CGeometry> CreateUnitTrianglePNTT()
{
    auto g = std::make_unique<CGeometry>(3, 1);

    uint32* idx = reinterpret_cast<uint32*>(g->AddStream(Vertex::USAGE_INDEX, Vertex::TYPE_UINT));
    idx[0] = 0;
    idx[1] = 1;
    idx[2] = 2;

    Vector3f* pos = reinterpret_cast<Vector3f*>(g->AddStream(Vertex::USAGE_POSITION, Vertex::TYPE_FLOAT3));
    pos[0] = Vector3f(-0.65f, -0.55f, 0.f);
    pos[1] = Vector3f(0.65f, -0.55f, 0.f);
    pos[2] = Vector3f(0.f, 0.7f, 0.f);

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

    EditorCameraMover m_CamController;
    CameraControllerUE cameraControl_;

    Camera camera_;

    CScreen* mMainScreen = nullptr;

    int32 m_fbW = 0;
    int32 m_fbH = 0;

    std::unique_ptr<CGeometry> m_demoTriangleGeom;
    CGPUGeometryBuffer* m_demoGpuBuffer = nullptr;
    BaseShader m_demoVs;
    BaseShader m_demoPs;
    uint32 m_demoDrawProgram = 0;

    CGeometry* m_gunGeometry = nullptr;
    CGPUGeometryBuffer* m_gunGpuBuffer = nullptr;
    Transform m_gunTransform;
};

OpenGLTest::~OpenGLTest()
{
    if (m_demoDrawProgram != 0)
    {
        glDeleteProgram(static_cast<GLuint>(m_demoDrawProgram));
        m_demoDrawProgram = 0;
    }
    delete m_demoGpuBuffer;
    m_demoGpuBuffer = nullptr;
    delete m_gunGpuBuffer;
    m_gunGpuBuffer = nullptr;
    m_demoTriangleGeom.reset();
}

bool OpenGLTest::OnInitApp()
{
    mMainScreen = CPlatform::MainScreen;
    cameraControl_.Transform_.LootAt(Vector3f(0.f, -2.0f, 1.0f), Vector3f(0.0f, 0.0f, 0.0f), Vector3f::UNIT_Z);

    camera_.SetFov(Mathf::PI / 4.0f);

    GEventDisPatcher->AddKeyEventListener(this);
    GEventDisPatcher->AddMouseEventListener(this);

    GEventDisPatcher->AddMouseEventListener(&m_CamController);
    GEventDisPatcher->AddMouseEventListener(&cameraControl_);

    GSimpleRendering.Initialize();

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
        m_fbW = sz.Width;
        m_fbH = sz.Height;
    }

    m_demoTriangleGeom = CreateUnitTrianglePNTT();
    if (GRenderDevice != nullptr && m_demoTriangleGeom != nullptr)
    {
        m_demoGpuBuffer =
            GRenderDevice->CreateGeometryBuffer(m_demoTriangleGeom.get(), CVertexFactoryPNTT::Instance);
        if (m_demoGpuBuffer == nullptr)
        {
            GLog->Warning("OpenGLTest: CreateGeometryBuffer failed for demo triangle.");
        }

        const String shaderDir = "../dev/data/shader/";
        const String auroraAsset = shaderDir + "opengltest_triangle.aurashader";
        AuroraLoadedShaderStages aurora;
        const AuroraShaderError auroraErr = AuroraLoadShaderAssetFromFile(auroraAsset, RendererType::OpenGL, aurora);

        bool demoVsOk = false;
        bool demoPsOk = false;

        if (auroraErr.ok)
        {
            demoVsOk = m_demoVs.InitFromShaderCode(BaseShader::VERTEX_SHADER, auroraAsset, aurora.vertexSource);
            demoPsOk = m_demoPs.InitFromShaderCode(BaseShader::PIXEL_SHADER, auroraAsset, aurora.pixelSource);
        }

        if (!auroraErr.ok || !demoVsOk || !demoPsOk)
        {
            if (GLog != nullptr)
            {
                if (!auroraErr.ok)
                {
                    GLog->Warning("OpenGLTest: Aurora shader \"%s\" failed (%s), using split .vert/.frag.",
                                  auroraAsset.c_str(), auroraErr.message.c_str());
                }
                else if (!demoVsOk || !demoPsOk)
                {
                    GLog->Warning("OpenGLTest: InitFromShaderCode after Aurora load failed, using split .vert/.frag.");
                }
            }
            demoVsOk = m_demoVs.LoadShaderFromFile(BaseShader::VERTEX_SHADER, shaderDir + "opengltest_triangle.vert");
            demoPsOk = m_demoPs.LoadShaderFromFile(BaseShader::PIXEL_SHADER, shaderDir + "opengltest_triangle.frag");
        }

        if (demoVsOk && demoPsOk)
        {
            auto* vo = static_cast<Aurora::GPUShaderObjectOGL*>(m_demoVs.mDeviceHandle);
            auto* fo = static_cast<Aurora::GPUShaderObjectOGL*>(m_demoPs.mDeviceHandle);
            m_demoDrawProgram = Aurora::CombineGLSingleStagePrograms(vo->program, fo->program);
            if (m_demoDrawProgram == 0)
            {
                GLog->Warning("OpenGLTest: CombineGLSingleStagePrograms failed (check shader paths and logs).");
            }
        }
        else
        {
            GLog->Warning(
                "OpenGLTest: demo shader LoadShaderFromFile failed (working dir should be Binaries; need "
                "../dev/data/shader/opengltest_triangle.*).");
        }
    }

    return true;
}

void OpenGLTest::OnResizeFrameBuffer(int width, int height)
{
    camera_.SetAspect(width / (float)height);
    m_fbW = width;
    m_fbH = height;
}

void OpenGLTest::OnUpdate(float dt)
{
    (void)dt;
    camera_.Transform_ = cameraControl_.Transform_;
}

void OpenGLTest::OnRender()
{
    GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
                         Color(0.2f, 0.2f, 0.2f, 1.f));

    if (m_demoDrawProgram != 0 && m_demoGpuBuffer != nullptr && m_fbW > 0 && m_fbH > 0)
    {
        GRenderDevice->SetViewport(0, 0, static_cast<uint>(m_fbW), static_cast<uint>(m_fbH));
        GRenderDevice->BindGraphicsProgram(m_demoDrawProgram);
        RenderOperator demoOp(m_demoGpuBuffer, RenderOperator::PT_TRIANGLELIST, 0, 0, 3, CVertexFactoryPNTT::Instance);
        GRenderDevice->ExecuteOperator(demoOp);
        GRenderDevice->BindGraphicsProgram(0);
    }

    if (m_gunGeometry != nullptr && m_gunGpuBuffer != nullptr && m_fbW > 0 && m_fbH > 0)
    {
        const ViewUniforms view = SimpleRendering::MakeViewUniforms(camera_, RectSize(m_fbW, m_fbH));
        DrawItem gun{m_gunTransform.GetMatrix(), m_gunGeometry, m_gunGpuBuffer};
        GSimpleRendering.Render(view, &gun, 1, false);
    }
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
