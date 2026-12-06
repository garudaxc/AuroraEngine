#include "OpenGL/GLRenderDeviceBase.h"
#include "Core/Log.h"
#include "OpenGLContextEGL.h"

namespace Aurora
{
namespace
{

class GLRenderDeviceGLES final : public GLRenderDeviceBase
{
public:
    bool Present() override
    {
        const bool presented = OpenGLContextEGL::Instance().swapBuffers();
        if (!presented && GLog != nullptr)
        {
            GLog->Error("GLRenderDeviceGLES::Present: eglSwapBuffers failed");
        }
        return presented;
    }

    void GetFrameBufferSize(uint& nWidth, uint& nHeight) override
    {
        nWidth = static_cast<uint>(OpenGLContextEGL::Instance().width());
        nHeight = static_cast<uint>(OpenGLContextEGL::Instance().height());
    }

protected:
    GLSLBuildOptions GetGLSLBuildOptions() const override { return DefaultGLES31GLSLBuildOptions(); }
    bool SupportsBaseVertex() const override { return false; }
};

} // namespace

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
        GLog->Info("CreateOpenGLESDevice: shared GLES device active");
    }
    return true;
}

} // namespace Aurora
