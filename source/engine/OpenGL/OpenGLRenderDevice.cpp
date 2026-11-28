#include "Resource/FileSystem.h"
#include "Resource/MaterialBase.h"
#include "Shader/Shader.h"
#include "Core/Log.h"
#include "Render/Renderer.h"
#include "PlatformWin.h"
#include "OpenGL/OpenGLContextWGL.h"
#include "OpenGL/OpenGLShaderLibrary.h"
#include "OpenGL/glad.h"

namespace Aurora
{

#if defined(_WIN32)
bool PresentOpenGLDeviceWGL();
#endif

char const* glErrorString(GLenum const err) noexcept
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

    case GL_STACK_OVERFLOW:
        return "GL_STACK_OVERFLOW";

    case GL_STACK_UNDERFLOW:
        return "GL_STACK_UNDERFLOW";

    case GL_OUT_OF_MEMORY:
        return "GL_OUT_OF_MEMORY";

    default:
        assert(!"unknown error");
        return nullptr;
    }
}

bool TestNoGLError(const String& Message = "")
{
    GLenum err;
    bool NoError = true;
    while ((err = glGetError()) != GL_NO_ERROR)
    {
        GLog->Error("GL error : %s (%s)", glErrorString(err), Message.c_str());
        NoError = false;
    }

    return NoError;
}

class GLRenderDevice : public IRenderDevice
{
public:
    ~GLRenderDevice() override;
    GPUShaderObject* CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader) override;
    Texture* CreateTexture(File* file) override;
    Texture* CreateTexture(Texture::Type type, const Texture::Desc& desc) override;
    RenderTarget* CreateRenderTarget(const RenderTarget::Desc& desc) override;
    void Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil) override;
    bool Present() override;
    CGPUGeometryBuffer* CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory) override;
    GPUShaderParameterBuffer* CreateShaderParameterBuffer(CShaderParameterBuffer* InBuffer) override;
    void UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* InBuffer, const Array<int8>& InData) override;
    RenderTarget* GetFrameBuffer() override;
    RenderTarget* GetDepthStencil() override;
    void GetFrameBufferSize(uint& nWidth, uint& nHeight) override;
    void SetRenderTarget(uint idx, RenderTarget* pRenderTarget) override;
    void SetDepthStencil(RenderTarget* pDepthStencil) override;
    void SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil) override;
    void ExecuteOperator(const RenderOperator& op) override;
    void SetViewport(int x, int y, uint width, uint height) override;
    void BindGraphicsProgram(uint32 program) override;
    void BindMaterial(const MaterialBase* material) override;
    void BindVertexShader(GPUShaderObject* shaderHandle) override;
    void BindPixelShader(GPUShaderObject* shaderHandle) override;
    Handle CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings) override;
    void BindTexture(Handle binding, Texture* texture) override;

    RenderStateObject* CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend, BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable) override;
    void BindBlendState(RenderStateObject* handle, const Color& BlendFactor) override;
    RenderStateObject* CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode, FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable) override;
    void BindRasterizerState(RenderStateObject* handle) override;

private:
};

static GLRenderDevice GLRenderDevice;

GLRenderDevice::~GLRenderDevice()
{
}

bool CreateOpenGLDevice(CScreen* InScreen)
{
    HWND MainWnd = GetHWNDFromScreen(InScreen);

    RectSize ScreenSize = InScreen->GetSize();

    if (!InitializeOpenGLDeviceWGL(MainWnd, ScreenSize.Width, ScreenSize.Height))
    {
        GLog->Error("InitializeOpenGLDeviceWGL failed!");
        return false;
    }

    InitializeOpenGLShaderCodeDatabase();

    GRenderDevice = &GLRenderDevice;
    GActiveRendererType = RendererType::OpenGL;

    return true;
}

GPUShaderObject* GLRenderDevice::CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader)
{
    const GLSLBuildOptions opts = DefaultDesktopGLSLBuildOptions();
    String buildCode = BuildGLSLShaderSource(code.text, InShader->mName, code.defines, GetOpenGLShaderCodeDatabase(), opts);
    GLog->Info("shader code:");
    GLog->Info("%s", buildCode.c_str());

    GLog->Info("compile shader %s", code.name.c_str());

    const uint32 program = CreateCompiledSingleShaderGLProgram(buildCode, InShader);
    if (program == 0)
    {
        return nullptr;
    }

    auto ShaderObject = new GPUShaderObjectOGL();
    ShaderObject->program = static_cast<GLuint>(program);
    return ShaderObject;
}

Texture* GLRenderDevice::CreateTexture(File* file)
{
    return nullptr;
}

Texture* GLRenderDevice::CreateTexture(Texture::Type type, const Texture::Desc& desc)
{
    return nullptr;
}

RenderTarget* GLRenderDevice::CreateRenderTarget(const RenderTarget::Desc& desc)
{
    return nullptr;
}

void GLRenderDevice::Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil)
{
    glClearColor(clearColor.r, clearColor.g, clearColor.b, clearColor.a);

    glClearDepthf(fDepth);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

bool GLRenderDevice::Present()
{
    glFlush();
#if defined(_WIN32)
    return PresentOpenGLDeviceWGL();
#else
    return true;
#endif
}

namespace
{

#define BUFFER_OFFSET(offset) reinterpret_cast<GLvoid*>(static_cast<uintptr_t>(offset))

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

CGPUGeometryBuffer* GLRenderDevice::CreateGeometryBuffer(const CGeometry* InGeometry, CVertexFactory* InVertexFactory)
{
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
            glEnableVertexAttribArray(Index);
            glVertexAttribPointer(Index, (int)NumElement, GL_FLOAT, GL_FALSE, Stride, BUFFER_OFFSET(Offset));
            Offset += CGeometry::GetSizeOfType((Vertex::ElemType)VertexItem.type);
            ++Index;
        }
    }

    vector<int8> IndexData;
    InGeometry->PrepareIndexData(IndexData);

    glGenBuffers(1, &indexBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, IndexData.size(), IndexData.data(), GL_STATIC_DRAW);

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    if (!TestNoGLError("GLRenderDevice::CreateGeometryBuffer"))
    {
        DestroyPartialGeometry(vertexArray, vertexBuffer, indexBuffer);
        return nullptr;
    }

    assert(InGeometry->GetIndexStride() > 0);
    const uint indexStride = InGeometry->GetIndexStride();
    const GLsizei indexCount = static_cast<GLsizei>(IndexData.size() / indexStride);

    CGPUGeometryBufferGL* GPUBuffer = new CGPUGeometryBufferGL();
    GPUBuffer->mVertexArray = vertexArray;
    GPUBuffer->mVertexBuffer = vertexBuffer;
    GPUBuffer->mIndexBuffer = indexBuffer;
    GPUBuffer->mIndexCount = indexCount;
    GPUBuffer->mIndexType = indexStride == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;

    return GPUBuffer;
}

GPUShaderParameterBuffer* GLRenderDevice::CreateShaderParameterBuffer(CShaderParameterBuffer* InBuffer)
{
    return new GPUShaderParameterBuffer();
}

void GLRenderDevice::UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* InBuffer, const Array<int8>& InData)
{
    IRenderDevice::UpdateGPUShaderParameterBuffer(InBuffer, InData);
}

RenderTarget* GLRenderDevice::GetFrameBuffer()
{
    return nullptr;
}

RenderTarget* GLRenderDevice::GetDepthStencil()
{
    return nullptr;
}

void GLRenderDevice::GetFrameBufferSize(uint& nWidth, uint& nHeight)
{
}

void GLRenderDevice::SetRenderTarget(uint idx, RenderTarget* pRenderTarget)
{
}

void GLRenderDevice::SetDepthStencil(RenderTarget* pDepthStencil)
{
}

void GLRenderDevice::SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil)
{
}

void GLRenderDevice::SetViewport(int x, int y, uint width, uint height)
{
    glViewport(x, y, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
}

void GLRenderDevice::BindGraphicsProgram(uint32 program)
{
    glUseProgram(static_cast<GLuint>(program));
}

void GLRenderDevice::BindMaterial(const MaterialBase* material)
{
    if (material == nullptr)
    {
        return;
    }
    material->Bind();
}

void GLRenderDevice::ExecuteOperator(const RenderOperator& op)
{
    auto GeometryBuffer = static_cast<CGPUGeometryBufferGL*>(op.GeometryBuffer);
    if (GeometryBuffer == nullptr || GeometryBuffer->mVertexArray == 0)
    {
        return;
    }

    const GLenum mode = MapRenderOperatorPrimitive(op.PrimType);
    const GLsizei drawCount = op.IndexCount > 0 ? static_cast<GLsizei>(op.IndexCount) : GeometryBuffer->mIndexCount;

    const unsigned indexElemBytes = GeometryBuffer->mIndexType == GL_UNSIGNED_SHORT ? 2u : 4u;
    const uintptr_t indexByteOffset = static_cast<uintptr_t>(op.StartIndex) * indexElemBytes;

    glBindVertexArray(GeometryBuffer->mVertexArray);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, GeometryBuffer->mIndexBuffer);

    if (op.BaseVertexIndex != 0)
    {
        glDrawElementsBaseVertex(mode,
                                 drawCount,
                                 GeometryBuffer->mIndexType,
                                 reinterpret_cast<const void*>(indexByteOffset),
                                 op.BaseVertexIndex);
    }
    else
    {
        glDrawElements(mode,
                       drawCount,
                       GeometryBuffer->mIndexType,
                       reinterpret_cast<const void*>(indexByteOffset));
    }
}

void GLRenderDevice::BindVertexShader(GPUShaderObject* shaderHandle)
{
    if (shaderHandle == nullptr)
    {
        glUseProgram(0);
        return;
    }
    auto* ogl = static_cast<GPUShaderObjectOGL*>(shaderHandle);
    glUseProgram(ogl->program);
}

void GLRenderDevice::BindPixelShader(GPUShaderObject* shaderHandle)
{
    if (shaderHandle == nullptr)
    {
        glUseProgram(0);
        return;
    }
    auto* ogl = static_cast<GPUShaderObjectOGL*>(shaderHandle);
    glUseProgram(ogl->program);
}

Handle GLRenderDevice::CreateShaderTextureBinding(GPUShaderObject* shaderHandle, const ShaderTextureBinding& bindings)
{
    return 0;
}

void GLRenderDevice::BindTexture(Handle binding, Texture* texture)
{
}

RenderStateObject* GLRenderDevice::CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend, BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable)
{
    return new RenderStateObject();
}

void GLRenderDevice::BindBlendState(RenderStateObject* handle, const Color& BlendFactor)
{
}

RenderStateObject* GLRenderDevice::CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode, FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable)
{
    return new RenderStateObject();
}

void GLRenderDevice::BindRasterizerState(RenderStateObject* handle)
{
}

struct VertexLayoutInfo
{
};
static vector<VertexLayoutInfo*> VertexLayouts_;

}  // namespace Aurora
