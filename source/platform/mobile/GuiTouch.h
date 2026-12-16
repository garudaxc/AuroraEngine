#pragma once

#include "Scene/Input.h"

namespace Aurora
{

class CScreen;

bool ImGuiTouch_Init(CScreen* screen);
void ImGuiTouch_NewFrame(float dt, float width, float height);
void ImGuiTouch_Shutdown();
void ImGuiTouch_Reset();
void ImGuiTouch_HandleTouch(const TouchEvent& event);

}  // namespace Aurora
