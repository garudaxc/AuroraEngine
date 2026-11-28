#include "Scene/CGeometry.h"
#include "GPUShaderObjectGLES.h"
#include "Render/Renderer.h"
#include "Core/Log.h"
#include "OpenGLContextEGL.h"
#include "OpenGL/OpenGLShaderLibrary.h"
#include "Shader/Shader.h"

#include <cassert>
#include <cstdint>

namespace Aurora
{

class GLRenderDeviceGLES final : public IRenderDevice
{
public:
    GPUShaderObject* CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader) override;
    Texture* CreateTexture(File* file) override;
    Texture* CreateTexture(Texture::Type type, const Texture::Desc& desc) override;
    RenderTarget* CreateRenderTarget(const RenderTarget::Desc& desc) override;

    void Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil) override;
    bool Present() override;

    RenderTarget* GetFrameBuffer() override;
    RenderTarget* GetDepthStencil() override;
    void GetFrameBufferSize(uint& nWidth, uint& nHeight) override;

    void SetRenderTarget(uint idx, RenderTarget* pRenderTarget) override;
    void SetDepthStencil(RenderTarget* pDepthStencil) override;
    void SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil) override;

    CGPUGeometryBuffer* CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory) override;
    void ExecuteOperator(const RenderOperator& op) override;

    void SetViewport(int x, int y, uint width, uint height) override;
    void BindGraphicsProgram(uint32 program) override;

    void BindVertexShader(GPUShaderObject* shaderHandle) override;
    void BindPixelShader(GPUShaderObject* shaderHandle) override;

    Handle CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings) override;
    void BindTexture(Handle binding, Texture* texture) override;
};

GPUShaderObject* GLRenderDeviceGLES::CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader)
{
    if (InShader == nullptr)
    {
        return nullptr;
    }

    const GLSLBuildOptions opts = DefaultGLES31GLSLBuildOptions();
    String buildCode =
        BuildGLSLShaderSource(code.text, InShader->mName, code.defines, GetOpenGLShaderCodeDatabase(), opts);

    if (GLog != nullptr)
    {
        GLog->Info("GLES compile shader %s", code.name.c_str());
        GLog->Info("%s", buildCode.c_str());
    }

    const uint32 program = CreateCompiledSingleShaderGLProgram(buildCode, InShader);
    if (program == 0)
    {
        return nullptr;
    }

    auto* obj = new GPUShaderObjectGLES();
    obj->program = static_cast<GLuint>(program);
    return obj;
}

Texture* GLRenderDeviceGLES::CreateTexture(File*)
{
    return nullptr;
}

Texture* GLRenderDeviceGLES::CreateTexture(Texture::Type, const Texture::Desc&)
{
    return nullptr;
}

RenderTarget* GLRenderDeviceGLES::CreateRenderTarget(const RenderTarget::Desc&)
{
    return nullptr;
}

void GLRenderDeviceGLES::Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil)
{
    GLbitfield mask = 0;
    if (clearMask & CLEAR_FRAME_BUFFER)
    {
        mask |= GL_COLOR_BUFFER_BIT;
    }
    if (clearMask & CLEAR_DEPTH_BUFFER)
    {
        mask |= GL_DEPTH_BUFFER_BIT;
    }
    if (clearMask & CLEAR_STENCIL_BUFFER)
    {
        mask |= GL_STENCIL_BUFFER_BIT;
    }
    glClearColor(clearColor.r, clearColor.g, clearColor.b, clearColor.a);
    glClearDepthf(fDepth);
    glClearStencil(static_cast<GLint>(nStencil));
    glClear(mask);
}

bool GLRenderDeviceGLES::Present()
{
    const bool presented = OpenGLContextEGL::Instance().swapBuffers();
    if (!presented && GLog != nullptr)
    {
        GLog->Error("GLRenderDeviceGLES::Present: eglSwapBuffers failed");
    }
    return presented;
}

RenderTarget* GLRenderDeviceGLES::GetFrameBuffer()
{
    return nullptr;
}

RenderTarget* GLRenderDeviceGLES::GetDepthStencil()
{
    return nullptr;
}

void GLRenderDeviceGLES::GetFrameBufferSize(uint& nWidth, uint& nHeight)
{
    nWidth = static_cast<uint>(OpenGLContextEGL::Instance().width());
    nHeight = static_cast<uint>(OpenGLContextEGL::Instance().height());
}

void GLRenderDeviceGLES::SetRenderTarget(uint, RenderTarget*)
{
}

void GLRenderDeviceGLES::SetDepthStencil(RenderTarget*)
{
}

void GLRenderDeviceGLES::SetRenderTarget(uint, RenderTarget**, RenderTarget*)
{
}

namespace
{

#define BUFFER_OFFSET(offset) reinterpret_cast<GLvoid*>(static_cast<uintptr_t>(offset))

static bool TestNoGLErrorGLES(const char* message)
{
    GLenum err;
    bool ok = true;
    while ((err = glGetError()) != GL_NO_ERROR)
    {
        if (GLog != nullptr)
        {
            GLog->Error("GLES error 0x%x (%s)", static_cast<unsigned>(err), message);
        }
        ok = false;
    }
    return ok;
}

static GLenum MapRenderOperatorPrimitive(RenderOperator::EPrimitiveType prim)
{
    switch (prim)
    {
    case RenderOperator::POINT_LIST:
        return GL_POINTS;
    case RenderOperator::PT_LINELIST:
        return GL_LINES;
    case RenderOperator::PT_LINESTRIP:
        return GL_LINE_STRIP;
    case RenderOperator::PT_TRIANGLELIST:
        return GL_TRIANGLES;
    case RenderOperator::PT_TRIANGLESTRIP:
        return GL_TRIANGLE_STRIP;
    default:
        return GL_TRIANGLES;
    }
}

static void DestroyPartialGeometry(GLuint vao, GLuint vbo, GLuint ibo)
{
    if (ibo != 0)
    {
        glDeleteBuffers(1, &ibo);
    }
    if (vbo != 0)
    {
        glDeleteBuffers(1, &vbo);
    }
    if (vao != 0)
    {
        glDeleteVertexArrays(1, &vao);
    }
}

class CGPUGeometryBufferGL : public CGPUGeometryBuffer
{
public:
    ~CGPUGeometryBufferGL() override
    {
        if (mVertexArray != 0)
        {
            glDeleteVertexArrays(1, &mVertexArray);
            mVertexArray = 0;
        }
        if (mVertexBuffer != 0)
        {
            glDeleteBuffers(1, &mVertexBuffer);
            mVertexBuffer = 0;
        }
        if (mIndexBuffer != 0)
        {
            glDeleteBuffers(1, &mIndexBuffer);
            mIndexBuffer = 0;
        }
    }

    GLuint mVertexArray = 0;
    GLuint mVertexBuffer = 0;
    GLuint mIndexBuffer = 0;
    GLsizei mIndexCount = 0;
    GLenum mIndexType = GL_UNSIGNED_INT;
};

}  // namespace

CGPUGeometryBuffer* GLRenderDeviceGLES::CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory)
{
    if (InGeometry == nullptr || InVertexFactory == nullptr)
    {
        return nullptr;
    }

    GLuint vertexArray = 0;
    GLuint vertexBuffer = 0;
    GLuint indexBuffer = 0;

    glGenVertexArrays(1, &vertexArray);
    glBindVertexArray(vertexArray);

    vector<int8> vertexData;
    InGeometry->PrepareVertexData(vertexData, InVertexFactory->mVertexLayouts);

    glGenBuffers(1, &vertexBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, static_cast<ptrdiff_t>(vertexData.size()), vertexData.data(), GL_STATIC_DRAW);

    {
        int Index = 0;
        int Offset = 0;
        uint Stride = InVertexFactory->GetStride();
        for (auto& VertexItem : InVertexFactory->mVertexLayouts)
        {
            uint NumElement = Vertex::NumElement((Vertex::ElemType)(VertexItem.type));
            glEnableVertexAttribArray(static_cast<GLuint>(Index));
            glVertexAttribPointer(static_cast<GLuint>(Index), static_cast<GLint>(NumElement), GL_FLOAT, GL_FALSE,
                                  static_cast<GLsizei>(Stride), BUFFER_OFFSET(static_cast<uintptr_t>(Offset)));
            Offset += static_cast<int>(CGeometry::GetSizeOfType((Vertex::ElemType)VertexItem.type));
            ++Index;
        }
    }

    vector<int8> IndexData;
    InGeometry->PrepareIndexData(IndexData);

    glGenBuffers(1, &indexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<ptrdiff_t>(IndexData.size()), IndexData.data(), GL_STATIC_DRAW);

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    if (!TestNoGLErrorGLES("GLRenderDeviceGLES::CreateGeometryBuffer"))
    {
        DestroyPartialGeometry(vertexArray, vertexBuffer, indexBuffer);
        return nullptr;
    }

    assert(InGeometry->GetIndexStride() > 0);
    const uint indexStride = InGeometry->GetIndexStride();
    const GLsizei indexCount = static_cast<GLsizei>(IndexData.size() / indexStride);

    auto* GPUBuffer = new CGPUGeometryBufferGL();
    GPUBuffer->mVertexArray = vertexArray;
    GPUBuffer->mVertexBuffer = vertexBuffer;
    GPUBuffer->mIndexBuffer = indexBuffer;
    GPUBuffer->mIndexCount = indexCount;
    GPUBuffer->mIndexType = indexStride == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;

    return GPUBuffer;
}

void GLRenderDeviceGLES::ExecuteOperator(const RenderOperator& op)
{
    auto* GeometryBuffer = static_cast<CGPUGeometryBufferGL*>(op.GeometryBuffer);
    if (GeometryBuffer == nullptr || GeometryBuffer->mVertexArray == 0)
    {
        return;
    }

    if (op.BaseVertexIndex != 0)
    {
        if (GLog != nullptr)
        {
            GLog->Warning("GLRenderDeviceGLES::ExecuteOperator: BaseVertexIndex!=0 not supported on GLES path; draw skipped");
        }
        return;
    }

    const GLenum mode = MapRenderOperatorPrimitive(op.PrimType);
    const GLsizei drawCount = op.IndexCount > 0 ? static_cast<GLsizei>(op.IndexCount) : GeometryBuffer->mIndexCount;

    const unsigned indexElemBytes = GeometryBuffer->mIndexType == GL_UNSIGNED_SHORT ? 2u : 4u;
    const uintptr_t indexByteOffset = static_cast<uintptr_t>(op.StartIndex) * indexElemBytes;

    glBindVertexArray(GeometryBuffer->mVertexArray);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, GeometryBuffer->mIndexBuffer);

    glDrawElements(mode, drawCount, GeometryBuffer->mIndexType, reinterpret_cast<const void*>(indexByteOffset));
}

void GLRenderDeviceGLES::SetViewport(int x, int y, uint width, uint height)
{
    glViewport(x, y, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
}

void GLRenderDeviceGLES::BindGraphicsProgram(uint32 program)
{
    glUseProgram(static_cast<GLuint>(program));
}

void GLRenderDeviceGLES::BindVertexShader(GPUShaderObject* shaderHandle)
{
    if (shaderHandle == nullptr)
    {
        glUseProgram(0);
        return;
    }
    auto* gles = static_cast<GPUShaderObjectGLES*>(shaderHandle);
    glUseProgram(gles->program);
}

void GLRenderDeviceGLES::BindPixelShader(GPUShaderObject* shaderHandle)
{
    if (shaderHandle == nullptr)
    {
        glUseProgram(0);
        return;
    }
    auto* gles = static_cast<GPUShaderObjectGLES*>(shaderHandle);
    glUseProgram(gles->program);
}

Handle GLRenderDeviceGLES::CreateShaderTextureBinding(GPUShaderObject*, const ShaderTextureBinding&)
{
    return 0;
}

void GLRenderDeviceGLES::BindTexture(Handle, Texture*)
{
}

bool CreateOpenGLESDevice(CScreen*)
{
    if (!OpenGLContextEGL::Instance().valid())
    {
        if (GLog != nullptr)
        {
            GLog->Error("CreateOpenGLESDevice: EGL context is not ready");
        }
        return false;
    }

    InitializeOpenGLShaderCodeDatabase();

    static GLRenderDeviceGLES s_device;
    GRenderDevice = &s_device;
    GActiveRendererType = RendererType::OpenGL;
    if (GLog != nullptr)
    {
        GLog->Info("CreateOpenGLESDevice: minimal GLES device active");
    }
    return true;
}

}  // namespace Aurora
