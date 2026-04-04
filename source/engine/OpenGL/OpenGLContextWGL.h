#pragma once

#if defined(_WIN32)

#include <windows.h>

namespace Aurora
{

bool InitializeOpenGLDeviceWGL(HWND hwnd, int InWidth, int InHeight);

// 双缓冲 WGL：将后备缓冲交换到前台（每帧 Present 必须调用）。
bool PresentOpenGLDeviceWGL();

}

#endif
