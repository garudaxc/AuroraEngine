#pragma once

#include "Scene/Input.h"

namespace Aurora
{

class CScreen;

bool ImGuiAndroid_Init(CScreen* screen);
void ImGuiAndroid_NewFrame(float dt, float width, float height);
void ImGuiAndroid_Shutdown();
void ImGuiAndroid_HandleTouch(const TouchEvent& event);

}  // namespace Aurora
