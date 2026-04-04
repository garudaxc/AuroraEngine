#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <jni.h>

#define LOG_TAG "GaEngineNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#ifndef EGL_CONTEXT_MAJOR_VERSION_KHR
#define EGL_CONTEXT_MAJOR_VERSION_KHR 0x3098
#endif
#ifndef EGL_CONTEXT_MINOR_VERSION_KHR
#define EGL_CONTEXT_MINOR_VERSION_KHR 0x30FB
#endif

namespace {

EGLDisplay g_display = EGL_NO_DISPLAY;
EGLSurface g_surface = EGL_NO_SURFACE;
EGLContext g_context = EGL_NO_CONTEXT;
ANativeWindow* g_window = nullptr;
bool g_initialized = false;

void destroyEgl()
{
    if (g_display != EGL_NO_DISPLAY)
    {
        eglMakeCurrent(g_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (g_surface != EGL_NO_SURFACE && g_display != EGL_NO_DISPLAY)
    {
        eglDestroySurface(g_display, g_surface);
        g_surface = EGL_NO_SURFACE;
    }
    if (g_context != EGL_NO_CONTEXT && g_display != EGL_NO_DISPLAY)
    {
        eglDestroyContext(g_display, g_context);
        g_context = EGL_NO_CONTEXT;
    }
    if (g_display != EGL_NO_DISPLAY)
    {
        eglTerminate(g_display);
        g_display = EGL_NO_DISPLAY;
    }
    if (g_window != nullptr)
    {
        ANativeWindow_release(g_window);
        g_window = nullptr;
    }
    g_initialized = false;
}

bool initEgl(ANativeWindow* window)
{
    g_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_display == EGL_NO_DISPLAY)
    {
        LOGE("eglGetDisplay failed");
        return false;
    }

    EGLint major = 0;
    EGLint minor = 0;
    if (!eglInitialize(g_display, &major, &minor))
    {
        LOGE("eglInitialize failed");
        return false;
    }
    LOGI("EGL version %d.%d", major, minor);

    if (!eglBindAPI(EGL_OPENGL_ES_API))
    {
        LOGE("eglBindAPI failed");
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
    if (!eglChooseConfig(g_display, attribs, &config, 1, &numConfigs) || numConfigs < 1)
    {
        LOGE("eglChooseConfig failed");
        return false;
    }

    const EGLint ctx31Attribs[] = {
        EGL_CONTEXT_MAJOR_VERSION_KHR,
        3,
        EGL_CONTEXT_MINOR_VERSION_KHR,
        1,
        EGL_NONE,
    };

    g_context = eglCreateContext(g_display, config, EGL_NO_CONTEXT, ctx31Attribs);
    if (g_context == EGL_NO_CONTEXT)
    {
        LOGI("ES 3.1 context failed (err=0x%x), trying ES 3.0", eglGetError());
        const EGLint ctx3Attribs[] = {
            EGL_CONTEXT_CLIENT_VERSION,
            3,
            EGL_NONE,
        };
        g_context = eglCreateContext(g_display, config, EGL_NO_CONTEXT, ctx3Attribs);
    }
    if (g_context == EGL_NO_CONTEXT)
    {
        LOGE("eglCreateContext failed 0x%x", eglGetError());
        return false;
    }

    g_surface = eglCreateWindowSurface(g_display, config, window, nullptr);
    if (g_surface == EGL_NO_SURFACE)
    {
        LOGE("eglCreateWindowSurface failed 0x%x", eglGetError());
        eglDestroyContext(g_display, g_context);
        g_context = EGL_NO_CONTEXT;
        return false;
    }

    if (!eglMakeCurrent(g_display, g_surface, g_surface, g_context))
    {
        LOGE("eglMakeCurrent failed 0x%x", eglGetError());
        eglDestroySurface(g_display, g_surface);
        g_surface = EGL_NO_SURFACE;
        eglDestroyContext(g_display, g_context);
        g_context = EGL_NO_CONTEXT;
        return false;
    }

    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    LOGI("GL: %s", version ? version : "(null)");

    glClearColor(0.1f, 0.35f, 0.2f, 1.0f);
    g_initialized = true;
    return true;
}

}  // namespace

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeSurfaceCreated(JNIEnv* env, jobject,
                                                                                            jobject jsurface)
{
    destroyEgl();

    ANativeWindow* window = ANativeWindow_fromSurface(env, jsurface);
    if (window == nullptr)
    {
        LOGE("ANativeWindow_fromSurface failed");
        return;
    }
    g_window = window;

    if (!initEgl(window))
    {
        LOGE("initEgl failed");
        destroyEgl();
    }
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeSurfaceDestroyed(JNIEnv*, jobject)
{
    destroyEgl();
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeDraw(JNIEnv*, jobject)
{
    if (!g_initialized || g_display == EGL_NO_DISPLAY)
    {
        return;
    }
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (!eglSwapBuffers(g_display, g_surface))
    {
        LOGE("eglSwapBuffers failed 0x%x", eglGetError());
    }
}
