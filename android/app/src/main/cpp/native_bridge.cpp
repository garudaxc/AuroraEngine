#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <jni.h>
#include <cstddef>

#include "Log.h"
#include "Platform.h"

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
EGLConfig g_config = nullptr;
ANativeWindow* g_window = nullptr;
bool g_initialized = false;
int g_viewport_w = 0;
int g_viewport_h = 0;

bool g_engine_core_started = false;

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
    Aurora::GLog->Finalize();
    g_engine_core_started = false;
}

GLuint g_demo_program = 0;
GLuint g_demo_vao = 0;
GLuint g_demo_vbo = 0;
GLint g_demo_loc_angle = -1;
float g_demo_angle = 0.f;

static const char kVs[] = R"(#version 300 es
uniform float u_angle;
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec3 a_color;
out vec3 v_color;
void main() {
    float c = cos(u_angle);
    float s = sin(u_angle);
    vec2 p = vec2(c * a_pos.x - s * a_pos.y, s * a_pos.x + c * a_pos.y);
    gl_Position = vec4(p * 0.85, 0.0, 1.0);
    v_color = a_color;
}
)";

static const char kFs[] = R"(#version 300 es
precision highp float;
in vec3 v_color;
out vec4 o_frag;
void main() {
    o_frag = vec4(v_color, 1.0);
}
)";

GLuint compileShader(GLenum type, const char* src)
{
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[512];
        glGetShaderInfoLog(sh, sizeof(log), nullptr, log);
        LOGE("compileShader failed: %s", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

GLuint linkProgram(GLuint vs, GLuint fs)
{
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "a_pos");
    glBindAttribLocation(prog, 1, "a_color");
    glLinkProgram(prog);
    glDetachShader(prog, vs);
    glDetachShader(prog, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok)
    {
        char log[512];
        glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
        LOGE("linkProgram failed: %s", log);
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

void destroyDemoGl()
{
    if (g_demo_vbo != 0)
    {
        glDeleteBuffers(1, &g_demo_vbo);
        g_demo_vbo = 0;
    }
    if (g_demo_vao != 0)
    {
        glDeleteVertexArrays(1, &g_demo_vao);
        g_demo_vao = 0;
    }
    if (g_demo_program != 0)
    {
        glDeleteProgram(g_demo_program);
        g_demo_program = 0;
    }
    g_demo_loc_angle = -1;
}

bool initDemoGl()
{
    destroyDemoGl();

    GLuint vs = compileShader(GL_VERTEX_SHADER, kVs);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, kFs);
    if (vs == 0 || fs == 0)
    {
        return false;
    }

    g_demo_program = linkProgram(vs, fs);
    if (g_demo_program == 0)
    {
        return false;
    }

    g_demo_loc_angle = glGetUniformLocation(g_demo_program, "u_angle");

    struct Vertex
    {
        float x, y;
        float r, g, b;
    };
    const Vertex verts[] = {
        {0.0f, 0.55f, 1.0f, 0.35f, 0.2f},
        {-0.5f, -0.45f, 0.2f, 0.85f, 1.0f},
        {0.5f, -0.45f, 0.35f, 1.0f, 0.35f},
    };

    glGenVertexArrays(1, &g_demo_vao);
    glGenBuffers(1, &g_demo_vbo);
    glBindVertexArray(g_demo_vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_demo_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, r)));
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    GLenum err = glGetError();
    if (err != GL_NO_ERROR)
    {
        LOGE("initDemoGl GL error 0x%x", err);
        destroyDemoGl();
        return false;
    }

    LOGI("demo GL: colored triangle + rotation (temporary)");
    return true;
}

void destroyEgl()
{
    if (g_display != EGL_NO_DISPLAY && g_context != EGL_NO_CONTEXT && g_surface != EGL_NO_SURFACE)
    {
        eglMakeCurrent(g_display, g_surface, g_surface, g_context);
        destroyDemoGl();
    }

    shutdownEngineCore();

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
    g_config = nullptr;
    g_viewport_w = 0;
    g_viewport_h = 0;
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
    g_config = config;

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

    glClearColor(0.08f, 0.1f, 0.14f, 1.0f);
    g_viewport_w = ANativeWindow_getWidth(window);
    g_viewport_h = ANativeWindow_getHeight(window);
    if (g_viewport_w > 0 && g_viewport_h > 0)
    {
        glViewport(0, 0, g_viewport_w, g_viewport_h);
    }

    if (!initDemoGl())
    {
        LOGE("initDemoGl failed; will only clear screen");
    }

    g_demo_angle = 0.f;
    startupEngineCore();
    g_initialized = true;
    return true;
}

bool recreateWindowSurface(ANativeWindow* window, int width, int height)
{
    if (g_display == EGL_NO_DISPLAY || g_context == EGL_NO_CONTEXT || g_config == nullptr)
    {
        return false;
    }
    if (width <= 0 || height <= 0)
    {
        return false;
    }

    if (!eglMakeCurrent(g_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT))
    {
        LOGE("eglMakeCurrent (detach) failed 0x%x", eglGetError());
        return false;
    }

    if (g_surface != EGL_NO_SURFACE)
    {
        eglDestroySurface(g_display, g_surface);
        g_surface = EGL_NO_SURFACE;
    }

    g_surface = eglCreateWindowSurface(g_display, g_config, window, nullptr);
    if (g_surface == EGL_NO_SURFACE)
    {
        LOGE("eglCreateWindowSurface (resize) failed 0x%x", eglGetError());
        return false;
    }

    if (!eglMakeCurrent(g_display, g_surface, g_surface, g_context))
    {
        LOGE("eglMakeCurrent (resize) failed 0x%x", eglGetError());
        eglDestroySurface(g_display, g_surface);
        g_surface = EGL_NO_SURFACE;
        return false;
    }

    g_viewport_w = width;
    g_viewport_h = height;
    glViewport(0, 0, width, height);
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

    if (g_window != nullptr)
    {
        ANativeWindow_release(g_window);
    }
    g_window = window;

    if (!recreateWindowSurface(g_window, width, height))
    {
        LOGE("nativeSurfaceChanged: recreateWindowSurface failed");
    }
    else
    {
        LOGI("EGL surface resized %dx%d", width, height);
    }
}

extern "C" JNIEXPORT void JNICALL Java_com_gaengine_app_MainActivity_nativeDraw(JNIEnv*, jobject)
{
    if (!g_initialized || g_display == EGL_NO_DISPLAY)
    {
        return;
    }
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (g_demo_program != 0 && g_demo_vao != 0)
    {
        g_demo_angle += 0.02f;
        if (g_demo_angle > 6.2831853f)
        {
            g_demo_angle -= 6.2831853f;
        }

        glUseProgram(g_demo_program);
        if (g_demo_loc_angle >= 0)
        {
            glUniform1f(g_demo_loc_angle, g_demo_angle);
        }
        glBindVertexArray(g_demo_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glUseProgram(0);
    }

    if (!eglSwapBuffers(g_display, g_surface))
    {
        LOGE("eglSwapBuffers failed 0x%x", eglGetError());
    }
}
