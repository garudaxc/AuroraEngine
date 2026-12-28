#if defined(GA_ANDROID_CHARACTER)
#include "AndroidCharacterApp.h"
#else
#include "AndroidFbxViewerApp.h"
#include "Scene/InputInjector.h"
#endif
#include "AndroidFileSystem.h"
#include "AndroidHost.h"
#include "Core/AgentServer.h"
#include "Core/Log.h"
#include "Scene/Input.h"

#include <android/asset_manager_jni.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <string>

namespace
{

JavaVM* g_javaVm = nullptr;
jobject g_activityGlobalRef = nullptr;
jobject g_assetManagerGlobalRef = nullptr;
jmethodID g_openPickerMethod = nullptr;
jmethodID g_requestFinishMethod = nullptr;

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

void CallActivityVoidMethod(jmethodID method)
{
    if (g_javaVm == nullptr || g_activityGlobalRef == nullptr || method == nullptr)
    {
        return;
    }
    JNIEnv* env = nullptr;
    bool attached = false;
    const jint status = g_javaVm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED)
    {
        if (g_javaVm->AttachCurrentThread(&env, nullptr) != JNI_OK)
        {
            return;
        }
        attached = true;
    }
    else if (status != JNI_OK || env == nullptr)
    {
        return;
    }

    env->CallVoidMethod(g_activityGlobalRef, method);
    if (env->ExceptionCheck())
    {
        env->ExceptionClear();
    }

    if (attached)
    {
        g_javaVm->DetachCurrentThread();
    }
}

#if !defined(GA_ANDROID_CHARACTER)
void RequestAndroidOpenFbxDialog()
{
    CallActivityVoidMethod(g_openPickerMethod);
}
#endif

void RequestAndroidFinish()
{
    CallActivityVoidMethod(g_requestFinishMethod);
}

#if !defined(GA_ANDROID_CHARACTER)
Aurora::AndroidHostCallbacks BuildHostCallbacks()
{
    Aurora::AndroidHostCallbacks cb;
    cb.onCoreStarted = []() {
#if defined(GA_ENABLE_AGENT_RUNTIME) && GA_ENABLE_AGENT_RUNTIME
        FbxViewer::AndroidFbxViewerApp::Instance().RegisterAgentBindings(Aurora::GetAgentServer());
#endif
    };
    cb.onCoreStopping = []() {
#if defined(GA_ENABLE_AGENT_RUNTIME) && GA_ENABLE_AGENT_RUNTIME
        FbxViewer::AndroidFbxViewerApp::Instance().UnregisterAgentBindings(Aurora::GetAgentServer());
#endif
    };
    cb.onSurfaceCreated = [](Aurora::CScreenAndroid* screen, ANativeWindow* window) -> bool {
        return FbxViewer::AndroidFbxViewerApp::Instance().OnSurfaceCreated(screen, window);
    };
    cb.onSurfaceChanged = [](Aurora::CScreenAndroid* screen, ANativeWindow* window, int width, int height) {
        FbxViewer::AndroidFbxViewerApp::Instance().OnSurfaceChanged(screen, window, width, height);
    };
    cb.onSurfaceDestroyed = [](Aurora::CScreenAndroid* screen) {
        FbxViewer::AndroidFbxViewerApp::Instance().OnSurfaceDestroyed(screen);
    };
    cb.onFrame = [](float dt) {
        Aurora::InputInjector::Get().TickFrame(Aurora::GEventDisPatcher);
        FbxViewer::AndroidFbxViewerApp::Instance().OnFrame(dt);
        return true;
    };
    cb.onCaptureFrame = [](Aurora::FramePixels& outPixels, bool includeUi, std::string& error) -> bool {
        return FbxViewer::AndroidFbxViewerApp::Instance().CaptureFrame(outPixels, includeUi, error);
    };
    cb.onRenderDiagnosticFrame = [](std::string& error) -> bool {
        return FbxViewer::AndroidFbxViewerApp::Instance().RenderDiagnosticFrame(error);
    };
    cb.onRequestQuit = []() {
        RequestAndroidFinish();
    };
    cb.onMessage = [](const Aurora::AndroidMessage& message, Aurora::AndroidMessageReply& reply) -> bool {
        return FbxViewer::AndroidFbxViewerApp::Instance().OnMessage(message, reply);
    };
    return cb;
}
#endif

}  // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*)
{
    g_javaVm = vm;
    return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeOnCreate(JNIEnv* env,
                                                                                    jobject activity,
                                                                                    jobject assetManager,
                                                                                    jstring internalDataPath,
                                                                                    jstring cachePath,
                                                                                    jfloat density,
                                                                                    jint dpi,
                                                                                    jstring agentMode,
                                                                                    jstring agentSocketName,
                                                                                    jstring demo)
{
    if (g_activityGlobalRef != nullptr)
    {
        env->DeleteGlobalRef(g_activityGlobalRef);
        g_activityGlobalRef = nullptr;
    }
    if (activity != nullptr)
    {
        g_activityGlobalRef = env->NewGlobalRef(activity);
        jclass cls = env->GetObjectClass(g_activityGlobalRef);
        g_openPickerMethod = cls != nullptr
            ? env->GetMethodID(cls, "openFbxFilePicker", "()V")
            : nullptr;
        g_requestFinishMethod = cls != nullptr
            ? env->GetMethodID(cls, "requestFinishFromNative", "()V")
            : nullptr;
        if (cls != nullptr)
        {
            env->DeleteLocalRef(cls);
        }
    }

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
    const std::string modeStr = JStringToStdString(env, agentMode);
    const std::string socketStr = JStringToStdString(env, agentSocketName);

    Aurora::AndroidHost& host = Aurora::AndroidHost::Instance();
#if defined(GA_ANDROID_CHARACTER)
    const char* defaultSocket = "aurora_character";
    auto callbacks = BuildCharacterCallbacks(JStringToStdString(env, demo));
    callbacks.onRequestQuit = RequestAndroidFinish;
    host.SetCallbacks(std::move(callbacks));
#else
    const char* defaultSocket = "aurora_agent";
    FbxViewer::AndroidFbxViewerApp::Instance().SetOpenFilePickerCallback(&RequestAndroidOpenFbxDialog);
    host.SetCallbacks(BuildHostCallbacks());
#endif
    host.OnAppCreate(nativeMgr, internalStr, cacheStr,
                     static_cast<float>(density), static_cast<Aurora::int32>(dpi),
                     modeStr.empty() ? "dev" : modeStr,
                     socketStr.empty() ? defaultSocket : socketStr);
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeOnDestroy(JNIEnv* env, jobject)
{
    Aurora::AndroidHost::Instance().OnAppDestroy();
    Aurora::SetAndroidAssetManager(nullptr);
#if !defined(GA_ANDROID_CHARACTER)
    FbxViewer::AndroidFbxViewerApp::Instance().SetOpenFilePickerCallback(nullptr);
#endif

    g_openPickerMethod = nullptr;
    g_requestFinishMethod = nullptr;
    if (g_activityGlobalRef != nullptr)
    {
        env->DeleteGlobalRef(g_activityGlobalRef);
        g_activityGlobalRef = nullptr;
    }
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

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeOpenModel(JNIEnv* env,
                                                                                     jobject,
                                                                                     jstring localPath)
{
#if !defined(GA_ANDROID_CHARACTER)
    const std::string path = JStringToStdString(env, localPath);
    if (!path.empty())
    {
        FbxViewer::AndroidFbxViewerApp::Instance().RequestOpenModel(path);
    }
#endif
}

extern "C" JNIEXPORT jstring JNICALL Java_com_gaengine_app_MainActivity_nativeSendAdbMessage(JNIEnv* env,
                                                                                            jobject,
                                                                                            jstring command,
                                                                                            jstring payload,
                                                                                            jint timeoutMs)
{
    Aurora::AndroidMessage msg;
    msg.command = JStringToStdString(env, command);
    msg.payload = JStringToStdString(env, payload);

    const Aurora::AndroidMessageReply reply =
        Aurora::AndroidHost::Instance().SendMessage(msg, static_cast<int>(timeoutMs));
    const Aurora::String jsonStr = Aurora::FormatAndroidMessageReplyJson(reply);
    return env->NewStringUTF(jsonStr.c_str());
}
