#include "OpenGL/GLRenderDeviceBase.h"
#include "OpenGL/GLPlatformHeaders.h"
#include "Core/Log.h"
#include "Core/Profiler.h"
#include "Shader/Shader.h"

#include <cassert>
#include <cstdint>

namespace Aurora
{
namespace
{

const char* MapGLErrorString(GLenum err) noexcept
{
    switch (err)
    {
    case GL_NO_ERROR:
        return "GL_NO_ERROR";
    case GL_INVALID_ENUM:
        return "GL_INVALID_ENUM";
    case GL_INVALID_VALUE:
        return "GL_INVALID_VALUE";
    case GL_INVALID_OPERATION:
        return "GL_INVALID_OPERATION";
#if !defined(__ANDROID__)
    case GL_STACK_OVERFLOW:
        return "GL_STACK_OVERFLOW";
    case GL_STACK_UNDERFLOW:
        return "GL_STACK_UNDERFLOW";
#endif
    case GL_OUT_OF_MEMORY:
        return "GL_OUT_OF_MEMORY";
    default:
        return "GL_UNKNOWN_ERROR";
    }
}

bool TestNoGLError(const char* message)
{
    GLenum err = GL_NO_ERROR;
    bool ok = true;
    while ((err = glGetError()) != GL_NO_ERROR)
    {
        if (GLog != nullptr)
        {
            GLog->Error("GL error : %s (0x%x) (%s)", MapGLErrorString(err),
                static_cast<unsigned>(err), message);
        }
        ok = false;
    }
    return ok;
}

GLenum MapRenderOperatorPrimitive(RenderOperator::EPrimitiveType prim)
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

void DestroyPartialGeometry(GLuint vao, GLuint vbo, GLuint ibo)
{
    if (ibo != 0)
        glDeleteBuffers(1, &ibo);
    if (vbo != 0)
        glDeleteBuffers(1, &vbo);
    if (vao != 0)
        glDeleteVertexArrays(1, &vao);
}

class CGPUGeometryBufferGL final : public CGPUGeometryBuffer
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

} // namespace

GPUShaderObject* GLRenderDeviceBase::CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader)
{
    if (InShader == nullptr)
        return nullptr;

    const GLSLBuildOptions opts = GetGLSLBuildOptions();
    String buildCode = BuildGLSLShaderSource(code.text, InShader->mName, code.defines,
        GetOpenGLShaderCodeDatabase(), opts);
    if (GLog != nullptr)
    {
        GLog->Info("shader code:");
        GLog->Info("%s", buildCode.c_str());
        GLog->Info("compile shader %s", code.name.c_str());
    }

    const uint32 program = CreateCompiledSingleShaderGLProgram(buildCode, InShader);
    if (program == 0)
        return nullptr;

    auto* shaderObject = new GPUShaderObjectOGL();
    shaderObject->program = static_cast<GLuint>(program);
    return shaderObject;
}

Texture* GLRenderDeviceBase::CreateTexture(File*)
{
    return nullptr;
}

Texture* GLRenderDeviceBase::CreateTexture(Texture::Type, const Texture::Desc&)
{
    return nullptr;
}

RenderTarget* GLRenderDeviceBase::CreateRenderTarget(const RenderTarget::Desc&)
{
    return nullptr;
}

void GLRenderDeviceBase::Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil)
{
    GLbitfield mask = 0;
    if (clearMask & CLEAR_FRAME_BUFFER)
    {
        glClearColor(clearColor.r, clearColor.g, clearColor.b, clearColor.a);
        mask |= GL_COLOR_BUFFER_BIT;
    }
    if (clearMask & CLEAR_DEPTH_BUFFER)
    {
        glClearDepthf(fDepth);
        mask |= GL_DEPTH_BUFFER_BIT;
    }
    if (clearMask & CLEAR_STENCIL_BUFFER)
    {
        glClearStencil(static_cast<GLint>(nStencil));
        mask |= GL_STENCIL_BUFFER_BIT;
    }
    if (mask != 0)
        glClear(mask);
}

RenderTarget* GLRenderDeviceBase::GetFrameBuffer()
{
    return nullptr;
}

RenderTarget* GLRenderDeviceBase::GetDepthStencil()
{
    return nullptr;
}

void GLRenderDeviceBase::SetRenderTarget(uint, RenderTarget*)
{
}

void GLRenderDeviceBase::SetDepthStencil(RenderTarget*)
{
}

void GLRenderDeviceBase::SetRenderTarget(uint, RenderTarget**, RenderTarget*)
{
}

CGPUGeometryBuffer* GLRenderDeviceBase::CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory)
{
    if (InGeometry == nullptr || InVertexFactory == nullptr)
        return nullptr;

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
        int index = 0;
        uintptr_t offset = 0;
        const uint stride = InVertexFactory->GetStride();
        for (const auto& vertexItem : InVertexFactory->mVertexLayouts)
        {
            const uint numElement = Vertex::NumElement(static_cast<Vertex::ElemType>(vertexItem.type));
            glEnableVertexAttribArray(static_cast<GLuint>(index));
            glVertexAttribPointer(static_cast<GLuint>(index), static_cast<GLint>(numElement),
                GL_FLOAT, GL_FALSE, static_cast<GLsizei>(stride), reinterpret_cast<const GLvoid*>(offset));
            offset += CGeometry::GetSizeOfType(static_cast<Vertex::ElemType>(vertexItem.type));
            ++index;
        }
    }

    vector<int8> indexData;
    InGeometry->PrepareIndexData(indexData);

    glGenBuffers(1, &indexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<ptrdiff_t>(indexData.size()), indexData.data(), GL_STATIC_DRAW);

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    if (!TestNoGLError("GLRenderDeviceBase::CreateGeometryBuffer"))
    {
        DestroyPartialGeometry(vertexArray, vertexBuffer, indexBuffer);
        return nullptr;
    }

    assert(InGeometry->GetIndexStride() > 0);
    const uint indexStride = InGeometry->GetIndexStride();
    const GLsizei indexCount = static_cast<GLsizei>(indexData.size() / indexStride);

    auto* gpuBuffer = new CGPUGeometryBufferGL();
    gpuBuffer->mVertexArray = vertexArray;
    gpuBuffer->mVertexBuffer = vertexBuffer;
    gpuBuffer->mIndexBuffer = indexBuffer;
    gpuBuffer->mIndexCount = indexCount;
    gpuBuffer->mIndexType = indexStride == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
    return gpuBuffer;
}

void GLRenderDeviceBase::ExecuteOperator(const RenderOperator& op)
{
    auto* geometryBuffer = static_cast<CGPUGeometryBufferGL*>(op.GeometryBuffer);
    if (geometryBuffer == nullptr || geometryBuffer->mVertexArray == 0)
        return;

    const GLenum mode = MapRenderOperatorPrimitive(op.PrimType);
    const GLsizei drawCount = op.IndexCount > 0 ? static_cast<GLsizei>(op.IndexCount) : geometryBuffer->mIndexCount;
    const unsigned indexElemBytes = geometryBuffer->mIndexType == GL_UNSIGNED_SHORT ? 2u : 4u;
    const uintptr_t indexByteOffset = static_cast<uintptr_t>(op.StartIndex) * indexElemBytes;

    glBindVertexArray(geometryBuffer->mVertexArray);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, geometryBuffer->mIndexBuffer);

#if !defined(__ANDROID__)
    if (op.BaseVertexIndex != 0 && SupportsBaseVertex())
    {
        glDrawElementsBaseVertex(mode, drawCount, geometryBuffer->mIndexType,
            reinterpret_cast<const void*>(indexByteOffset), op.BaseVertexIndex);
        Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
            static_cast<std::uint32_t>(drawCount > 0 ? drawCount : 0), 1u, true, false);
        return;
    }
#endif
    if (op.BaseVertexIndex != 0)
    {
        if (GLog != nullptr)
        {
            GLog->Warning("GLRenderDeviceBase::ExecuteOperator: BaseVertexIndex!=0 not supported on this backend; draw skipped");
        }
        return;
    }

    glDrawElements(mode, drawCount, geometryBuffer->mIndexType, reinterpret_cast<const void*>(indexByteOffset));
    Profiler::Get().RecordDrawCall(static_cast<std::int8_t>(op.PrimType),
        static_cast<std::uint32_t>(drawCount > 0 ? drawCount : 0), 1u, true, false);
}

void GLRenderDeviceBase::SetViewport(int x, int y, uint width, uint height)
{
    glViewport(x, y, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
}

void GLRenderDeviceBase::BindGraphicsProgram(uint32 program)
{
    glUseProgram(static_cast<GLuint>(program));
    if (program != 0)
        Profiler::Get().RecordShaderBind();
}

void GLRenderDeviceBase::BindVertexShader(GPUShaderObject* shaderHandle)
{
    if (shaderHandle == nullptr)
    {
        glUseProgram(0);
        return;
    }
    const auto* ogl = static_cast<const GPUShaderObjectOGL*>(shaderHandle);
    glUseProgram(static_cast<GLuint>(ogl->program));
    Profiler::Get().RecordShaderBind();
}

void GLRenderDeviceBase::BindPixelShader(GPUShaderObject* shaderHandle)
{
    if (shaderHandle == nullptr)
    {
        glUseProgram(0);
        return;
    }
    const auto* ogl = static_cast<const GPUShaderObjectOGL*>(shaderHandle);
    glUseProgram(static_cast<GLuint>(ogl->program));
    Profiler::Get().RecordShaderBind();
}

Handle GLRenderDeviceBase::CreateShaderTextureBinding(GPUShaderObject*, const ShaderTextureBinding&)
{
    return 0;
}

void GLRenderDeviceBase::BindTexture(Handle, Texture*)
{
}

} // namespace Aurora
