#include "AndroidOpenGLTestApp.h"

#include "Scene/CGeometry.h"
#include "GPUShaderObjectGLES.h"
#include "Core/Log.h"
#include "OpenGL/OpenGLShaderLibrary.h"
#include "System/Platform.h"
#include "Render/RHI/Renderer.h"
#include "Shader/Shader.h"

#include <GLES3/gl31.h>

#include <memory>

namespace Aurora
{

namespace
{

#include "AndroidOpenGLTestErrorShader.inl"

static void TryCompileUnityErrorShaderFromDevErrorshaderTxt()
{
    // 使用原始 GLSL 源码直接交给驱动编译，绕过 BuildGLSLShaderSource 注入的 #version 310 es，
    // 以便与 dev/errorshader.txt（Unity 导出的 #version 300 es）一致。

    const GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    const char* vsrc = kErrorShaderFromUnityVert;
    glShaderSource(vs, 1, &vsrc, nullptr);
    glCompileShader(vs);
    GLint ok = 0;
    glGetShaderiv(vs, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE)
    {
        if (GLog != nullptr)
        {
            GLog->Error("AndroidOpenGLTest: errorshader vertex compile failed: %s", GetGLShaderInfoLog(vs).c_str());
        }
        glDeleteShader(vs);
        return;
    }
    if (GLog != nullptr)
    {
        GLog->Info("AndroidOpenGLTest: dev/errorshader.txt vertex shader compile OK on device");
    }

    const GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    const char* fsrc = kErrorShaderFromUnityFrag;
    glShaderSource(fs, 1, &fsrc, nullptr);
    glCompileShader(fs);
    glGetShaderiv(fs, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE)
    {
        if (GLog != nullptr)
        {
            GLog->Error("AndroidOpenGLTest: errorshader fragment compile failed: %s", GetGLShaderInfoLog(fs).c_str());
        }
        glDeleteShader(vs);
        glDeleteShader(fs);
        return;
    }
    if (GLog != nullptr)
    {
        GLog->Info("AndroidOpenGLTest: dev/errorshader.txt fragment shader compile OK on device");
    }

    const GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE)
    {
        if (GLog != nullptr)
        {
            GLog->Error("AndroidOpenGLTest: errorshader link failed: %s", GetGLProgramInfoLog(prog).c_str());
        }
    }
    else if (GLog != nullptr)
    {
        GLog->Info("AndroidOpenGLTest new : dev/errorshader.txt VS+FS link OK on device");
    }

    glDetachShader(prog, vs);
    glDetachShader(prog, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);
    glDeleteProgram(prog);
}

static const char kOpenglTestTriangleVert[] = R"(
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aTangent;
layout(location = 3) in vec2 aTexCoord;

out vec3 vNormal;
out vec2 vTex;

void main()
{
    gl_Position = vec4(aPosition, 1.0);
    vNormal = aNormal;
    vTex = aTexCoord;
}
)";

static const char kOpenglTestTriangleFrag[] = R"(
in vec3 vNormal;
in vec2 vTex;

layout(location = 0) out vec4 FragColor;

void main()
{
    vec3 n = normalize(vNormal);
    float shade = 0.35 + 0.65 * abs(n.z);
    FragColor = vec4(vec3(0.15, 0.55, 0.25) * shade + vec3(0.2, 0.15, 0.05) * vTex.x, 1.0);
}
)";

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

CScreen* g_mainScreen = nullptr;
int32 g_fbW = 0;
int32 g_fbH = 0;

std::unique_ptr<CGeometry> g_demoTriangleGeom;
CGPUGeometryBuffer* g_demoGpuBuffer = nullptr;
BaseShader g_demoVs;
BaseShader g_demoPs;
uint32 g_demoDrawProgram = 0;

}  // namespace

bool AndroidOpenGLTest_Init(CScreen* mainScreen)
{
    AndroidOpenGLTest_Shutdown();

    g_mainScreen = mainScreen;
    if (g_mainScreen != nullptr)
    {
        RectSize sz = g_mainScreen->GetSize();
        g_fbW = sz.Width;
        g_fbH = sz.Height;
    }

    if (GRenderDevice == nullptr)
    {
        GLog->Error("AndroidOpenGLTest_Init: GRenderDevice is null");
        return false;
    }

    TryCompileUnityErrorShaderFromDevErrorshaderTxt();

    g_demoTriangleGeom = CreateUnitTrianglePNTT();
    if (g_demoTriangleGeom == nullptr)
    {
        return false;
    }

    g_demoGpuBuffer = GRenderDevice->CreateGeometryBuffer(g_demoTriangleGeom.get(), CVertexFactoryPNTT::Instance);
    if (g_demoGpuBuffer == nullptr)
    {
        GLog->Warning("AndroidOpenGLTest: CreateGeometryBuffer failed for demo triangle.");
    }

    g_demoVs.InitFromShaderCode(BaseShader::VERTEX_SHADER, "opengltest_triangle.vert", kOpenglTestTriangleVert);
    g_demoPs.InitFromShaderCode(BaseShader::PIXEL_SHADER, "opengltest_triangle.frag", kOpenglTestTriangleFrag);

    if (g_demoVs.mDeviceHandle != nullptr && g_demoPs.mDeviceHandle != nullptr)
    {
        auto* vo = static_cast<GPUShaderObjectGLES*>(g_demoVs.mDeviceHandle);
        auto* fo = static_cast<GPUShaderObjectGLES*>(g_demoPs.mDeviceHandle);
        g_demoDrawProgram = CombineGLSingleStagePrograms(vo->program, fo->program);
        if (g_demoDrawProgram == 0)
        {
            GLog->Warning("AndroidOpenGLTest: CombineGLSingleStagePrograms failed.");
        }
    }
    else
    {
        GLog->Warning("AndroidOpenGLTest: shader InitFromShaderCode failed.");
    }

    return true;
}

void AndroidOpenGLTest_Shutdown()
{
    if (g_demoDrawProgram != 0)
    {
        glDeleteProgram(static_cast<GLuint>(g_demoDrawProgram));
        g_demoDrawProgram = 0;
    }
    if (auto* vo = static_cast<GPUShaderObjectGLES*>(g_demoVs.mDeviceHandle))
    {
        if (vo->program != 0)
        {
            glDeleteProgram(vo->program);
        }
        delete vo;
        g_demoVs.mDeviceHandle = nullptr;
    }
    if (auto* fo = static_cast<GPUShaderObjectGLES*>(g_demoPs.mDeviceHandle))
    {
        if (fo->program != 0)
        {
            glDeleteProgram(fo->program);
        }
        delete fo;
        g_demoPs.mDeviceHandle = nullptr;
    }
    delete g_demoGpuBuffer;
    g_demoGpuBuffer = nullptr;
    g_demoTriangleGeom.reset();
    g_mainScreen = nullptr;
    g_fbW = 0;
    g_fbH = 0;
}

void AndroidOpenGLTest_OnResizeFrameBuffer(int width, int height)
{
    g_fbW = width;
    g_fbH = height;
}

void AndroidOpenGLTest_OnUpdate(float dt)
{
    (void)dt;
}

void AndroidOpenGLTest_OnRender()
{
    if (GRenderDevice == nullptr)
    {
        return;
    }

    GRenderDevice->Clear(IRenderDevice::CLEAR_FRAME_BUFFER | IRenderDevice::CLEAR_DEPTH_BUFFER,
                         Color(0.2f, 0.2f, 0.2f, 1.f));

    if (g_demoDrawProgram != 0 && g_demoGpuBuffer != nullptr && g_fbW > 0 && g_fbH > 0)
    {
        GRenderDevice->SetViewport(0, 0, static_cast<uint>(g_fbW), static_cast<uint>(g_fbH));
        GRenderDevice->BindGraphicsProgram(g_demoDrawProgram);
        RenderOperator demoOp(g_demoGpuBuffer, RenderOperator::PT_TRIANGLELIST, 0, 0, 3, CVertexFactoryPNTT::Instance);
        GRenderDevice->ExecuteOperator(demoOp);
        GRenderDevice->BindGraphicsProgram(0);
    }
}

}  // namespace Aurora
