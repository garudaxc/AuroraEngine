#pragma once

#if defined(_WIN32)

#include <windows.h>

namespace Aurora
{

bool InitializeOpenGLDeviceWGL(HWND hwnd, int InWidth, int InHeight);

}

#endif
