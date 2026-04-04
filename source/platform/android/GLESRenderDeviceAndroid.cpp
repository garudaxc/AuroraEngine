#include "Renderer.h"
#include "Log.h"
#include "OpenGLContextEGL.h"
#include "OpenGL/OpenGLShaderLibrary.h"
#include "Shader.h"

#include <GLES3/gl31.h>

namespace Aurora
{

class GPUShaderObjectGLES final : public GPUShaderObject
{
public:
    GLuint program = 0;
};

class GLRenderDeviceGLES final : public IRenderDevice
{
public:
    GPUShaderObject* CreateGPUShaderObject(const ShaderCode& code, BaseShader* InShader) override;
    Texture* CreateTexture(File* file) override;
    Texture* CreateTexture(Texture::Type type, const Texture::Desc& desc) override;
    RenderTarget* CreateRenderTarget(const RenderTarget::Desc& desc) override;

    void Clear(int clearMask, const Color& clearColor, float fDepth, uint8 nStencil) override;
    void Present() override;

    RenderTarget* GetFrameBuffer() override;
    RenderTarget* GetDepthStencil() override;
    void GetFrameBufferSize(uint& nWidth, uint& nHeight) override;

    void SetRenderTarget(uint idx, RenderTarget* pRenderTarget) override;
    void SetDepthStencil(RenderTarget* pDepthStencil) override;
    void SetRenderTarget(uint nRTs, RenderTarget** pRenderTargets, RenderTarget* pDepthStencil) override;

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

void GLRenderDeviceGLES::Present()
{
    if (!OpenGLContextEGL::Instance().swapBuffers() && GLog != nullptr)
    {
        GLog->Error("GLRenderDeviceGLES::Present: eglSwapBuffers failed");
    }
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

void GLRenderDeviceGLES::ExecuteOperator(const RenderOperator&)
{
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
    if (GLog != nullptr)
    {
        GLog->Info("CreateOpenGLESDevice: minimal GLES device active");
    }
    return true;
}

}  // namespace Aurora
