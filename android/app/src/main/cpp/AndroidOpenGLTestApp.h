#pragma once

namespace Aurora
{

class CScreen;

bool AndroidOpenGLTest_Init(CScreen* mainScreen);
void AndroidOpenGLTest_Shutdown();
void AndroidOpenGLTest_OnResizeFrameBuffer(int width, int height);
void AndroidOpenGLTest_OnUpdate(float dt);
void AndroidOpenGLTest_OnRender();

}  // namespace Aurora
