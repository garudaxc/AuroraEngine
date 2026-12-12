#pragma once

#include "Scene/Input.h"

namespace Aurora
{

void DispatchAndroidTouchEvent(const TouchEvent& event);
void DispatchAndroidKeyEvent(const KeyEvent& event);

}  // namespace Aurora
