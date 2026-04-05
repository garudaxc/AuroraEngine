#include "Render/Renderer.h"
#include "Core/Log.h"

namespace Aurora
{

#if defined(_WIN32)

bool CreateOpenGLDevice(CScreen* InScreen);

#if defined(USE_DX11)
bool CreateDX11Device(CScreen* InScreen);
#endif

IRenderDevice* IRenderDevice::CreateDevice(RendererType InType, CScreen* InScreen)
{
    if (InType == RendererType::DirectX11)
    {
#if defined(USE_DX11)
        CreateDX11Device(InScreen);
#else
        GLog->Error("CreateDevice: DirectX11 requested but engine was built without USE_DX11.");
#endif
    }
    else if (InType == RendererType::OpenGL)
    {
        CreateOpenGLDevice(InScreen);
    }

    return GRenderDevice;
}

#elif defined(__ANDROID__)

bool CreateOpenGLESDevice(CScreen* InScreen);

IRenderDevice* IRenderDevice::CreateDevice(RendererType InType, CScreen* InScreen)
{
    if (InType != RendererType::OpenGL)
    {
        GLog->Error("CreateDevice: Android build only supports RendererType::OpenGL.");
        return GRenderDevice;
    }

    CreateOpenGLESDevice(InScreen);
    return GRenderDevice;
}

#else

IRenderDevice* IRenderDevice::CreateDevice(RendererType InType, CScreen* InScreen)
{
    (void)InType;
    (void)InScreen;
    GLog->Error("CreateDevice: unsupported platform.");
    return GRenderDevice;
}

#endif

}  // namespace Aurora
