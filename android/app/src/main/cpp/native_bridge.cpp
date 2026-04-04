#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <GLES3/gl31.h>
#include <jni.h>
#include <cstddef>

#include "Log.h"
#include "OpenGLContextEGL.h"
#include "Platform.h"
#include "Renderer.h"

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
    Aurora::OpenGLContextEGL& ctx = Aurora::OpenGLContextEGL::Instance();
    if (ctx.valid())
    {
        ctx.makeCurrent();
        destroyDemoGl();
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

    glClearColor(0.08f, 0.1f, 0.14f, 1.0f);
    const int vw = ctx.width();
    const int vh = ctx.height();
    if (vw > 0 && vh > 0)
    {
        glViewport(0, 0, vw, vh);
    }

    if (!initDemoGl())
    {
        LOGE("initDemoGl failed; will only clear screen");
    }

    g_demo_angle = 0.f;

    g_android_main_screen.mScreenSize = Aurora::RectSize(vw, vh);
    Aurora::CPlatform::MainScreen = &g_android_main_screen;
    Aurora::IRenderDevice::CreateDevice(Aurora::RendererType::OpenGL, &g_android_main_screen);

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
        Aurora::GRenderDevice->Clear(Aurora::IRenderDevice::CLEAR_FRAME_BUFFER | Aurora::IRenderDevice::CLEAR_DEPTH_BUFFER,
                                     Aurora::Color(0.08f, 0.1f, 0.14f, 1.0f),
                                     1.0f,
                                     0);
    }
    else
    {
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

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

    if (Aurora::IRenderDevice::Initialized())
    {
        Aurora::GRenderDevice->Present();
    }
    else if (!ctx.swapBuffers())
    {
        LOGE("eglSwapBuffers failed");
    }
}
