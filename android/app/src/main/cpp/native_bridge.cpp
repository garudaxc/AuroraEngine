#include "AndroidOpenGLTestApp.h"

#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <GLES3/gl31.h>
#include <jni.h>
#include <cstddef>

#include "Core/Config.h"
#include "Resource/GltfMeshLoader.h"
#include "Core/Log.h"

#if defined(__ANDROID__)
#include <android/asset_manager_jni.h>
#endif
#include "OpenGLContextEGL.h"
#include "System/Platform.h"
#include "Render/Renderer.h"

#define LOG_TAG "GaEngineNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

bool g_initialized = false;

bool g_engine_core_started = false;

Aurora::CScreen g_android_main_screen;

void startupEngineCore()
{
    if (g_engine_core_started)
    {
        return;
    }
    Aurora::GLog->Initialize();
    Aurora::InitPlatform();
    Aurora::GLog->Info("EGL OK: gaengine_core (Log + PlatformAndroid) linked");
    g_engine_core_started = true;
}

void shutdownEngineCore()
{
    if (!g_engine_core_started)
    {
        return;
    }
    Aurora::Config::Finalize();
    Aurora::GLog->Finalize();
    g_engine_core_started = false;
}

void destroyEgl()
{
    Aurora::OpenGLContextEGL& ctx = Aurora::OpenGLContextEGL::Instance();
    if (ctx.valid())
    {
        ctx.makeCurrent();
        Aurora::AndroidOpenGLTest_Shutdown();
    }

    Aurora::GRenderDevice = nullptr;
    Aurora::CPlatform::MainScreen = nullptr;

    shutdownEngineCore();

    ctx.destroy();
    g_initialized = false;
}

bool initEgl(ANativeWindow* window)
{
    startupEngineCore();

    Aurora::OpenGLContextEGL& ctx = Aurora::OpenGLContextEGL::Instance();
    if (!ctx.create(window))
    {
        return false;
    }

    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    LOGI("GL: %s", version ? version : "(null)");

    const int vw = ctx.width();
    const int vh = ctx.height();
    if (vw > 0 && vh > 0)
    {
        glViewport(0, 0, vw, vh);
    }

    g_android_main_screen.mScreenSize = Aurora::RectSize(vw, vh);
    Aurora::CPlatform::MainScreen = &g_android_main_screen;
    Aurora::IRenderDevice::CreateDevice(Aurora::RendererType::OpenGL, &g_android_main_screen);

    if (!Aurora::AndroidOpenGLTest_Init(&g_android_main_screen))
    {
        LOGE("AndroidOpenGLTest_Init failed");
    }

    g_initialized = true;
    return true;
}

}  // namespace

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeInitAssetManager(JNIEnv* env, jobject,
                                                                                            jobject assetManager)
{
#if defined(__ANDROID__)
    Aurora::SetGltfAndroidAssetManager(AAssetManager_fromJava(env, assetManager));
#endif
}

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

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeSurfaceChanged(JNIEnv* env, jobject, jobject jsurface,
                                                                                          jint width, jint height)
{
    if (!g_initialized)
    {
        return;
    }

    ANativeWindow* window = ANativeWindow_fromSurface(env, jsurface);
    if (window == nullptr)
    {
        LOGE("nativeSurfaceChanged: ANativeWindow_fromSurface failed");
        return;
    }

    Aurora::OpenGLContextEGL& ctx = Aurora::OpenGLContextEGL::Instance();
    if (!ctx.resizeWindowSurface(window, width, height))
    {
        LOGE("nativeSurfaceChanged: resizeWindowSurface failed");
        return;
    }

    glViewport(0, 0, width, height);
    g_android_main_screen.mScreenSize = Aurora::RectSize(width, height);
    Aurora::AndroidOpenGLTest_OnResizeFrameBuffer(static_cast<int>(width), static_cast<int>(height));
    LOGI("EGL surface resized %dx%d", width, height);
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeDraw(JNIEnv*, jobject)
{
    Aurora::OpenGLContextEGL& ctx = Aurora::OpenGLContextEGL::Instance();
    if (!g_initialized || !ctx.valid())
    {
        return;
    }

    if (Aurora::IRenderDevice::Initialized())
    {
        Aurora::AndroidOpenGLTest_OnUpdate(1.f / 60.f);
        Aurora::AndroidOpenGLTest_OnRender();
        Aurora::GRenderDevice->Present();
    }
    else if (!ctx.swapBuffers())
    {
        LOGE("eglSwapBuffers failed");
    }
}
