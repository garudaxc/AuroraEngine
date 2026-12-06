#include "PlatformWin.h"
#include "OpenGL/GLRenderDeviceBase.h"
#include "OpenGL/GLPlatformHeaders.h"
#include "OpenGL/OpenGLContextWGL.h"
#include "Core/Log.h"
#include "Resource/MaterialBase.h"

namespace Aurora
{

#if defined(_WIN32)
bool PresentOpenGLDeviceWGL();
#endif

namespace
{

class GLRenderDevice final : public GLRenderDeviceBase
{
public:
    bool Present() override;
    void GetFrameBufferSize(uint& nWidth, uint& nHeight) override;
    void BindMaterial(const MaterialBase* material) override;

    GPUShaderParameterBuffer* CreateShaderParameterBuffer(CShaderParameterBuffer*) override;
    void UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer*, const Array<int8>&) override;
    RenderStateObject* CreateBlendState(bool BlendEnable, BlendFactor SrcBlend, BlendFactor DestBlend,
        BlendOp op, uint8 WriteMask, bool AlphaToCoverageEnable) override;
    RenderStateObject* CreateRasterizerState(bool FrontCounterClockwise, CullMode cullMode,
        FillMode fillMode, int DepthBias, int SlopeScaledDepthBias, bool AntialiasedLineEnable) override;

protected:
    GLSLBuildOptions GetGLSLBuildOptions() const override { return DefaultDesktopGLSLBuildOptions(); }
    bool SupportsBaseVertex() const override { return true; }
};

GLRenderDevice GOpenGLRenderDevice;

bool GLRenderDevice::Present()
{
    glFlush();
#if defined(_WIN32)
    return PresentOpenGLDeviceWGL();
#else
    return true;
#endif
}

void GLRenderDevice::GetFrameBufferSize(uint& nWidth, uint& nHeight)
{
    (void)nWidth;
    (void)nHeight;
}

void GLRenderDevice::BindMaterial(const MaterialBase* material)
{
    if (material != nullptr)
        material->Bind();
}

GPUShaderParameterBuffer* GLRenderDevice::CreateShaderParameterBuffer(CShaderParameterBuffer*)
{
    return new GPUShaderParameterBuffer();
}

void GLRenderDevice::UpdateGPUShaderParameterBuffer(GPUShaderParameterBuffer* InBuffer, const Array<int8>& InData)
{
    IRenderDevice::UpdateGPUShaderParameterBuffer(InBuffer, InData);
}

RenderStateObject* GLRenderDevice::CreateBlendState(bool, BlendFactor, BlendFactor, BlendOp, uint8, bool)
{
    return new RenderStateObject();
}

RenderStateObject* GLRenderDevice::CreateRasterizerState(bool, CullMode, FillMode, int, int, bool)
{
    return new RenderStateObject();
}

} // namespace

bool CreateOpenGLDevice(CScreen* InScreen)
{
    HWND mainWnd = GetHWNDFromScreen(InScreen);
    RectSize screenSize = InScreen->GetSize();

    if (!InitializeOpenGLDeviceWGL(mainWnd, screenSize.Width, screenSize.Height))
    {
        GLog->Error("InitializeOpenGLDeviceWGL failed!");
        return false;
    }

    InitializeOpenGLShaderCodeDatabase();
    GRenderDevice = &GOpenGLRenderDevice;
    GActiveRendererType = RendererType::OpenGL;
    return true;
}

} // namespace Aurora
