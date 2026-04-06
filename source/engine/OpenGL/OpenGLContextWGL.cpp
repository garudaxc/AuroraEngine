#if defined(_WIN32)

#include "OpenGL/OpenGLContextWGL.h"
#include "Core/Log.h"
#include "OpenGL/glad.h"
#include "OpenGL/glad_wgl.h"

#include <strsafe.h>

#pragma comment(lib, "opengl32.lib")

// WGL_ARB_framebuffer_sRGB — not in minimal glad_wgl.h
#ifndef WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB
#define WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB 0x20A9
#endif

static HDC s_WGLDeviceContext = nullptr;
static HGLRC s_WGLRenderContext = nullptr;

namespace Aurora
{

namespace
{

bool InitializeGLExtensions(HWND hwnd)
{
    HDC deviceContext;
    PIXELFORMATDESCRIPTOR pixelFormat;
    int error;
    HGLRC renderContext;

    deviceContext = GetDC(hwnd);
    if (!deviceContext)
    {
        return false;
    }

    error = SetPixelFormat(deviceContext, 1, &pixelFormat);
    if (error != 1)
    {
        return false;
    }

    renderContext = wglCreateContext(deviceContext);
    if (!renderContext)
    {
        return false;
    }

    error = wglMakeCurrent(deviceContext, renderContext);
    if (error != 1)
    {
        return false;
    }

    HDC hdcForGlad = GetDC(hwnd);

    int result = gladLoadWGL(hdcForGlad);

    if (!result)
    {
        GLog->Error("Load Wgl failed!");
        return false;
    }

    result = gladLoadGL();

    if (!result)
    {
        GLog->Error("Load GL error!");
        return false;
    }

    const char* GLVersion = (char*)glGetString(GL_VERSION);
    GLog->Info("OpenGL Version : %s", GLVersion);

    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(renderContext);
    renderContext = NULL;

    ReleaseDC(hwnd, deviceContext);
    deviceContext = 0;

    return true;
}

void ErrorMessage(LPTSTR lpszFunction)
{
    LPVOID lpMsgBuf;
    LPVOID lpDisplayBuf;
    DWORD dw = GetLastError();

    FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                  NULL,
                  dw,
                  MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                  (LPTSTR)&lpMsgBuf,
                  0,
                  NULL);

    lpDisplayBuf = (LPVOID)LocalAlloc(
        LMEM_ZEROINIT, (lstrlen((LPCTSTR)lpMsgBuf) + lstrlen((LPCTSTR)lpszFunction) + 40) * sizeof(TCHAR));
    StringCchPrintf((LPTSTR)lpDisplayBuf,
                    LocalSize(lpDisplayBuf) / sizeof(TCHAR),
                    TEXT("%s failed with error %d: %s"),
                    lpszFunction,
                    dw,
                    lpMsgBuf);
    MessageBox(NULL, (LPCTSTR)lpDisplayBuf, TEXT("Error"), MB_OK);
}

bool InitializeOpenGL(HWND hwnd, int screenWidth, int screenHeight, bool vsync)
{
    (void)screenWidth;
    (void)screenHeight;

    int pixelFormat[1];
    unsigned int formatCount;
    int result;
    int attributeList[5];

    s_WGLDeviceContext = GetDC(hwnd);
    if (!s_WGLDeviceContext)
    {
        return false;
    }

    const int attribListSRGB[] = {
        WGL_DRAW_TO_WINDOW_ARB,
        GL_TRUE,
        WGL_SUPPORT_OPENGL_ARB,
        GL_TRUE,
        WGL_DOUBLE_BUFFER_ARB,
        GL_TRUE,
        WGL_PIXEL_TYPE_ARB,
        WGL_TYPE_RGBA_ARB,
        WGL_COLOR_BITS_ARB,
        32,
        WGL_DEPTH_BITS_ARB,
        24,
        WGL_STENCIL_BITS_ARB,
        8,
        WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB,
        GL_TRUE,
        0,
    };

    const int attribListPlain[] = {
        WGL_DRAW_TO_WINDOW_ARB,
        GL_TRUE,
        WGL_SUPPORT_OPENGL_ARB,
        GL_TRUE,
        WGL_DOUBLE_BUFFER_ARB,
        GL_TRUE,
        WGL_PIXEL_TYPE_ARB,
        WGL_TYPE_RGBA_ARB,
        WGL_COLOR_BITS_ARB,
        32,
        WGL_DEPTH_BITS_ARB,
        24,
        WGL_STENCIL_BITS_ARB,
        8,
        0,
    };

    result = wglChoosePixelFormatARB(s_WGLDeviceContext, attribListSRGB, NULL, 1, pixelFormat, &formatCount);
    if (result != 1 || formatCount == 0)
    {
        result = wglChoosePixelFormatARB(s_WGLDeviceContext, attribListPlain, NULL, 1, pixelFormat, &formatCount);
        if (result != 1 || formatCount == 0)
        {
            GLog->Error("open gl wglChoosePixelFormatARB failed!");
            return false;
        }
        if (GLog != nullptr)
        {
            GLog->Warning("OpenGL: no sRGB-capable pixel format; linear-to-display gamma may be wrong.");
        }
    }

    PIXELFORMATDESCRIPTOR pfd = {0};

    result = SetPixelFormat(s_WGLDeviceContext, pixelFormat[0], &pfd);
    if (result != 1)
    {
        ErrorMessage(TEXT("SetPixelFormat"));
        return false;
    }

    attributeList[0] = WGL_CONTEXT_MAJOR_VERSION_ARB;
    attributeList[1] = 4;
    attributeList[2] = WGL_CONTEXT_MINOR_VERSION_ARB;
    attributeList[3] = 6;
    attributeList[4] = 0;

    s_WGLRenderContext = wglCreateContextAttribsARB(s_WGLDeviceContext, 0, attributeList);
    if (s_WGLRenderContext == NULL)
    {
        return false;
    }

    result = wglMakeCurrent(s_WGLDeviceContext, s_WGLRenderContext);
    if (result != 1)
    {
        return false;
    }

    glClearDepth(1.0f);
    glEnable(GL_DEPTH_TEST);
    glFrontFace(GL_CCW);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);

    // Linear lighting: shader writes linear RGB; sRGB conversion on write to default framebuffer.
    glEnable(GL_FRAMEBUFFER_SRGB);

    if (vsync)
    {
        result = wglSwapIntervalEXT(1);
    }
    else
    {
        result = wglSwapIntervalEXT(0);
    }

    if (result != 1)
    {
        return false;
    }

    return true;
}

LRESULT CALLBACK DummyWinProc(HWND hwnd, UINT umessage, WPARAM wparam, LPARAM lparam)
{
    if (umessage == WM_CLOSE)
    {
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProc(hwnd, umessage, wparam, lparam);
}

}  // namespace

bool PresentOpenGLDeviceWGL()
{
    if (s_WGLDeviceContext == nullptr)
    {
        return false;
    }
    if (SwapBuffers(s_WGLDeviceContext) == FALSE)
    {
        if (GLog != nullptr)
        {
            GLog->Error("PresentOpenGLDeviceWGL: SwapBuffers failed, GetLastError=0x%x", GetLastError());
        }
        return false;
    }
    return true;
}

bool InitializeOpenGLDeviceWGL(HWND hwnd, int InWidth, int InHeight)
{
    auto CreateDummyWindow = []() {
        int width = 800;
        int height = 600;

        HMODULE ModuleInstance = ::GetModuleHandle(nullptr);
        static wchar_t s_acWindowClass[] = L"Dummy GL Window";
        WNDCLASSEXW wc;
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
        wc.lpfnWndProc = DummyWinProc;
        wc.cbClsExtra = 0;
        wc.cbWndExtra = 0;
        wc.hInstance = ModuleInstance;
        wc.hIcon = nullptr;
        wc.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wc.lpszMenuName = nullptr;
        wc.lpszClassName = s_acWindowClass;
        wc.hIconSm = nullptr;

        ::RegisterClassExW(&wc);

        DWORD dwWindowStyle = WS_POPUP;

        RECT rcWindow;
        rcWindow.left = 0;
        rcWindow.right = width;
        rcWindow.top = 0;
        rcWindow.bottom = height;
        AdjustWindowRect(&rcWindow, dwWindowStyle, false);

        const wchar_t* appName = L"Aurora";

        HWND result = CreateWindowExW(WS_EX_APPWINDOW,
                                      s_acWindowClass,
                                      appName,
                                      dwWindowStyle,
                                      CW_USEDEFAULT,
                                      CW_USEDEFAULT,
                                      rcWindow.right - rcWindow.left,
                                      rcWindow.bottom - rcWindow.top,
                                      NULL,
                                      NULL,
                                      ModuleInstance,
                                      NULL);

        return result;
    };

    (void)InWidth;
    (void)InHeight;

    HWND TempWindow = CreateDummyWindow();
    if (!TempWindow)
    {
        return false;
    }

    bool ok = InitializeGLExtensions(TempWindow);
    if (!ok)
    {
        GLog->Error("Could not initialize the OpenGL extensions.");
        return false;
    }

    ok = InitializeOpenGL(hwnd, InWidth, InHeight, false);
    if (!ok)
    {
        GLog->Error("Could not initialize OpenGL, check if video card supports OpenGL 4.0.");
        return false;
    }

    return true;
}

}  // namespace Aurora

#endif
