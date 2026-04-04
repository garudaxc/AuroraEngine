#include "OpenGLContextEGL.h"

#include <android/log.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

#ifndef EGL_CONTEXT_MAJOR_VERSION_KHR
#define EGL_CONTEXT_MAJOR_VERSION_KHR 0x3098
#endif
#ifndef EGL_CONTEXT_MINOR_VERSION_KHR
#define EGL_CONTEXT_MINOR_VERSION_KHR 0x30FB
#endif

#define LOG_TAG "GaEngineEGL"
#define LOGE_EGL(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define LOGI_EGL(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

namespace Aurora
{

OpenGLContextEGL& OpenGLContextEGL::Instance()
{
    static OpenGLContextEGL s_instance;
    return s_instance;
}

static void releaseWindow(ANativeWindow*& w)
{
    if (w != nullptr)
    {
        ANativeWindow_release(w);
        w = nullptr;
    }
}

bool OpenGLContextEGL::valid() const
{
    return display_ != nullptr && surface_ != nullptr && context_ != nullptr;
}

void OpenGLContextEGL::destroy()
{
    EGLDisplay dpy = static_cast<EGLDisplay>(display_);
    EGLSurface surf = static_cast<EGLSurface>(surface_);
    EGLContext ctx = static_cast<EGLContext>(context_);

    if (dpy != EGL_NO_DISPLAY)
    {
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }

    if (surf != EGL_NO_SURFACE && dpy != EGL_NO_DISPLAY)
    {
        eglDestroySurface(dpy, surf);
    }
    if (ctx != EGL_NO_CONTEXT && dpy != EGL_NO_DISPLAY)
    {
        eglDestroyContext(dpy, ctx);
    }
    if (dpy != EGL_NO_DISPLAY)
    {
        eglTerminate(dpy);
    }

    releaseWindow(window_);

    surface_ = nullptr;
    context_ = nullptr;
    display_ = nullptr;
    config_ = nullptr;
    width_ = 0;
    height_ = 0;
}

bool OpenGLContextEGL::create(ANativeWindow* window)
{
    destroy();

    if (window == nullptr)
    {
        LOGE_EGL("create: null window");
        return false;
    }

    window_ = window;

    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY)
    {
        LOGE_EGL("eglGetDisplay failed");
        releaseWindow(window_);
        return false;
    }
    display_ = dpy;

    EGLint major = 0;
    EGLint minor = 0;
    if (!eglInitialize(dpy, &major, &minor))
    {
        LOGE_EGL("eglInitialize failed");
        destroy();
        return false;
    }
    LOGI_EGL("EGL version %d.%d", major, minor);

    if (!eglBindAPI(EGL_OPENGL_ES_API))
    {
        LOGE_EGL("eglBindAPI failed");
        destroy();
        return false;
    }

    const EGLint attribs[] = {
        EGL_RENDERABLE_TYPE,
        EGL_OPENGL_ES3_BIT_KHR,
        EGL_SURFACE_TYPE,
        EGL_WINDOW_BIT,
        EGL_BLUE_SIZE,
        8,
        EGL_GREEN_SIZE,
        8,
        EGL_RED_SIZE,
        8,
        EGL_DEPTH_SIZE,
        24,
        EGL_STENCIL_SIZE,
        8,
        EGL_NONE,
    };

    EGLConfig config = nullptr;
    EGLint numConfigs = 0;
    if (!eglChooseConfig(dpy, attribs, &config, 1, &numConfigs) || numConfigs < 1)
    {
        LOGE_EGL("eglChooseConfig failed");
        destroy();
        return false;
    }
    config_ = config;

    const EGLint ctx31Attribs[] = {
        EGL_CONTEXT_MAJOR_VERSION_KHR,
        3,
        EGL_CONTEXT_MINOR_VERSION_KHR,
        1,
        EGL_NONE,
    };

    EGLContext ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, ctx31Attribs);
    if (ctx == EGL_NO_CONTEXT)
    {
        LOGI_EGL("ES 3.1 context failed (err=0x%x), trying ES 3.0", eglGetError());
        const EGLint ctx3Attribs[] = {
            EGL_CONTEXT_CLIENT_VERSION,
            3,
            EGL_NONE,
        };
        ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, ctx3Attribs);
    }
    if (ctx == EGL_NO_CONTEXT)
    {
        LOGE_EGL("eglCreateContext failed 0x%x", eglGetError());
        destroy();
        return false;
    }
    context_ = ctx;

    EGLSurface surf = eglCreateWindowSurface(dpy, config, window, nullptr);
    if (surf == EGL_NO_SURFACE)
    {
        LOGE_EGL("eglCreateWindowSurface failed 0x%x", eglGetError());
        destroy();
        return false;
    }
    surface_ = surf;

    if (!eglMakeCurrent(dpy, surf, surf, ctx))
    {
        LOGE_EGL("eglMakeCurrent failed 0x%x", eglGetError());
        destroy();
        return false;
    }

    width_ = ANativeWindow_getWidth(window);
    height_ = ANativeWindow_getHeight(window);

    return true;
}

bool OpenGLContextEGL::resizeWindowSurface(ANativeWindow* window, int width, int height)
{
    EGLDisplay dpy = static_cast<EGLDisplay>(display_);
    EGLContext ctx = static_cast<EGLContext>(context_);
    EGLConfig config = static_cast<EGLConfig>(config_);

    if (dpy == EGL_NO_DISPLAY || ctx == EGL_NO_CONTEXT || config == nullptr)
    {
        return false;
    }
    if (width <= 0 || height <= 0 || window == nullptr)
    {
        return false;
    }

    if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT))
    {
        LOGE_EGL("resize: eglMakeCurrent detach failed 0x%x", eglGetError());
        return false;
    }

    EGLSurface oldSurf = static_cast<EGLSurface>(surface_);
    if (oldSurf != EGL_NO_SURFACE)
    {
        eglDestroySurface(dpy, oldSurf);
        surface_ = nullptr;
    }

    releaseWindow(window_);
    window_ = window;

    EGLSurface surf = eglCreateWindowSurface(dpy, config, window, nullptr);
    if (surf == EGL_NO_SURFACE)
    {
        LOGE_EGL("resize: eglCreateWindowSurface failed 0x%x", eglGetError());
        return false;
    }
    surface_ = surf;

    if (!eglMakeCurrent(dpy, surf, surf, ctx))
    {
        LOGE_EGL("resize: eglMakeCurrent failed 0x%x", eglGetError());
        eglDestroySurface(dpy, surf);
        surface_ = nullptr;
        return false;
    }

    width_ = width;
    height_ = height;
    return true;
}

bool OpenGLContextEGL::makeCurrent()
{
    EGLDisplay dpy = static_cast<EGLDisplay>(display_);
    EGLSurface surf = static_cast<EGLSurface>(surface_);
    EGLContext ctx = static_cast<EGLContext>(context_);
    if (dpy == EGL_NO_DISPLAY || surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT)
    {
        return false;
    }
    return eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE;
}

bool OpenGLContextEGL::swapBuffers()
{
    EGLDisplay dpy = static_cast<EGLDisplay>(display_);
    EGLSurface surf = static_cast<EGLSurface>(surface_);
    if (dpy == EGL_NO_DISPLAY || surf == EGL_NO_SURFACE)
    {
        return false;
    }
    return eglSwapBuffers(dpy, surf) == EGL_TRUE;
}

}  // namespace Aurora
