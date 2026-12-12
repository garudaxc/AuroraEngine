#include "AndroidOpenGLTestApp.h"

#include <android/asset_manager_jni.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <GLES3/gl31.h>
#include <jni.h>
#include <string>

#include "AndroidFileSystem.h"
#include "AndroidHost.h"
#include "Core/Log.h"
#include "OpenGLContextEGL.h"
#include "Render/Renderer.h"
#include "Scene/Input.h"

namespace
{

jobject g_assetManagerGlobalRef = nullptr;

std::string JStringToStdString(JNIEnv* env, jstring jstr)
{
    if (jstr == nullptr)
    {
        return {};
    }
    const char* chars = env->GetStringUTFChars(jstr, nullptr);
    if (chars == nullptr)
    {
        return {};
    }
    std::string result(chars);
    env->ReleaseStringUTFChars(jstr, chars);
    return result;
}

void CleanupSurfaceResources()
{
    Aurora::OpenGLContextEGL& ctx = Aurora::OpenGLContextEGL::Instance();
    if (ctx.valid())
    {
        ctx.makeCurrent();
        Aurora::AndroidOpenGLTest_Shutdown();
    }
    Aurora::GRenderDevice = nullptr;
    ctx.destroy();
}

Aurora::AndroidHostCallbacks BuildHostCallbacks()
{
    Aurora::AndroidHostCallbacks cb;
    cb.onSurfaceCreated = [](Aurora::CScreenAndroid* screen, ANativeWindow* window) -> bool {
        CleanupSurfaceResources();

        Aurora::OpenGLContextEGL& ctx = Aurora::OpenGLContextEGL::Instance();
        if (!ctx.create(window))
        {
            if (Aurora::GLog != nullptr)
            {
                Aurora::GLog->Error("OpenGLContextEGL::create failed");
            }
            return false;
        }

        const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        if (Aurora::GLog != nullptr)
        {
            Aurora::GLog->Info("GL: %s", version ? version : "(null)");
        }

        const int vw = ctx.width();
        const int vh = ctx.height();
        if (vw > 0 && vh > 0)
        {
            glViewport(0, 0, vw, vh);
        }

        screen->mScreenSize = Aurora::RectSize(vw, vh);
        Aurora::IRenderDevice::CreateDevice(Aurora::RendererType::OpenGL, screen);

        if (!Aurora::AndroidOpenGLTest_Init(screen))
        {
            if (Aurora::GLog != nullptr)
            {
                Aurora::GLog->Error("AndroidOpenGLTest_Init failed");
            }
        }
        return true;
    };

    cb.onSurfaceChanged = [](Aurora::CScreenAndroid* screen, ANativeWindow* window, int width, int height) {
        Aurora::OpenGLContextEGL& ctx = Aurora::OpenGLContextEGL::Instance();
        if (!ctx.valid())
        {
            ANativeWindow_release(window);
            return;
        }
        if (!ctx.resizeWindowSurface(window, width, height))
        {
            if (Aurora::GLog != nullptr)
            {
                Aurora::GLog->Error("nativeSurfaceChanged: resizeWindowSurface failed");
            }
            return;
        }

        glViewport(0, 0, width, height);
        screen->mScreenSize = Aurora::RectSize(width, height);
        Aurora::AndroidOpenGLTest_OnResizeFrameBuffer(width, height);
        if (Aurora::GLog != nullptr)
        {
            Aurora::GLog->Info("EGL surface resized %dx%d", width, height);
        }
    };

    cb.onSurfaceDestroyed = [](Aurora::CScreenAndroid*) {
        CleanupSurfaceResources();
    };

    cb.onFrame = [](float dt) {
        Aurora::OpenGLContextEGL& ctx = Aurora::OpenGLContextEGL::Instance();
        if (!ctx.valid())
        {
            return;
        }

        if (Aurora::IRenderDevice::Initialized())
        {
            Aurora::AndroidOpenGLTest_OnUpdate(dt);
            Aurora::AndroidOpenGLTest_OnRender();
            Aurora::GRenderDevice->Present();
        }
        else if (!ctx.swapBuffers())
        {
            if (Aurora::GLog != nullptr)
            {
                Aurora::GLog->Error("eglSwapBuffers failed");
            }
        }
    };

    return cb;
}

}  // namespace

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeOnCreate(JNIEnv* env,
                                                                                    jobject,
                                                                                    jobject assetManager,
                                                                                    jstring internalDataPath,
                                                                                    jstring cachePath,
                                                                                    jfloat density,
                                                                                    jint dpi)
{
    if (g_assetManagerGlobalRef != nullptr)
    {
        env->DeleteGlobalRef(g_assetManagerGlobalRef);
        g_assetManagerGlobalRef = nullptr;
    }

    AAssetManager* nativeMgr = nullptr;
    if (assetManager != nullptr)
    {
        g_assetManagerGlobalRef = env->NewGlobalRef(assetManager);
        nativeMgr = AAssetManager_fromJava(env, g_assetManagerGlobalRef);
    }

    const std::string internalStr = JStringToStdString(env, internalDataPath);
    const std::string cacheStr = JStringToStdString(env, cachePath);

    Aurora::AndroidHost& host = Aurora::AndroidHost::Instance();
    host.SetCallbacks(BuildHostCallbacks());
    host.OnAppCreate(nativeMgr, internalStr, cacheStr, static_cast<float>(density), static_cast<Aurora::int32>(dpi));
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeOnDestroy(JNIEnv* env, jobject)
{
    Aurora::AndroidHost::Instance().OnAppDestroy();
    Aurora::SetAndroidAssetManager(nullptr);

    if (g_assetManagerGlobalRef != nullptr)
    {
        env->DeleteGlobalRef(g_assetManagerGlobalRef);
        g_assetManagerGlobalRef = nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeOnResume(JNIEnv*, jobject)
{
    Aurora::AndroidHost::Instance().OnResume();
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeOnPause(JNIEnv*, jobject)
{
    Aurora::AndroidHost::Instance().OnPause();
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeSurfaceCreated(JNIEnv* env,
                                                                                          jobject,
                                                                                          jobject jsurface)
{
    ANativeWindow* window = ANativeWindow_fromSurface(env, jsurface);
    if (window == nullptr)
    {
        if (Aurora::GLog != nullptr)
        {
            Aurora::GLog->Error("ANativeWindow_fromSurface failed");
        }
        return;
    }

    Aurora::AndroidHost::Instance().OnSurfaceCreated(window);
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeSurfaceDestroyed(JNIEnv*, jobject)
{
    Aurora::AndroidHost::Instance().OnSurfaceDestroyed();
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeSurfaceChanged(JNIEnv* env,
                                                                                          jobject,
                                                                                          jobject jsurface,
                                                                                          jint width,
                                                                                          jint height)
{
    ANativeWindow* window = ANativeWindow_fromSurface(env, jsurface);
    if (window == nullptr)
    {
        if (Aurora::GLog != nullptr)
        {
            Aurora::GLog->Error("nativeSurfaceChanged: ANativeWindow_fromSurface failed");
        }
        return;
    }

    Aurora::AndroidHost::Instance().OnSurfaceChanged(window, static_cast<int>(width), static_cast<int>(height));
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeOnTouch(JNIEnv*,
                                                                                   jobject,
                                                                                   jint action,
                                                                                   jint pointerId,
                                                                                   jfloat x,
                                                                                   jfloat y)
{
    Aurora::TouchEvent ev;
    ev.Type = static_cast<Aurora::uint16>(action);
    ev.PointerId = static_cast<Aurora::int32>(pointerId);
    ev.xPos = static_cast<float>(x);
    ev.yPos = static_cast<float>(y);
    Aurora::AndroidHost::Instance().OnTouch(ev);
}
