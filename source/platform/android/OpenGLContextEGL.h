#pragma once

#include <android/native_window.h>

namespace Aurora
{

class OpenGLContextEGL
{
public:
    static OpenGLContextEGL& Instance();

    bool create(ANativeWindow* window);
    void destroy();

    bool resizeWindowSurface(ANativeWindow* window, int width, int height);

    bool makeCurrent();
    bool swapBuffers();

    int width() const { return width_; }
    int height() const { return height_; }

    bool valid() const;

    void* nativeDisplay() const { return display_; }
    void* nativeSurface() const { return surface_; }
    void* nativeContext() const { return context_; }

    OpenGLContextEGL(const OpenGLContextEGL&) = delete;
    OpenGLContextEGL& operator=(const OpenGLContextEGL&) = delete;

private:
    OpenGLContextEGL() = default;

    void* display_ = nullptr;
    void* surface_ = nullptr;
    void* context_ = nullptr;
    void* config_ = nullptr;
    ANativeWindow* window_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

}  // namespace Aurora
