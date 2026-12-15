#include "Core/stdheader.h"
#include "Scene/InputState.h"

namespace Aurora
{

InputState::~InputState()
{
    Detach();
}

void InputState::Attach(EventDispatcher* dispatcher)
{
    if (dispatcher_ == dispatcher)
        return;
    Detach();
    dispatcher_ = dispatcher;
    if (dispatcher_)
    {
        dispatcher_->AddKeyEventListener(this);
        dispatcher_->AddMouseEventListener(this);
        dispatcher_->AddFocusEventListener(this);
    }
}

void InputState::Detach()
{
    if (!dispatcher_)
        return;
    dispatcher_->RemoveKeyEventListener(this);
    dispatcher_->RemoveMouseEventListener(this);
    dispatcher_->RemoveFocusEventListener(this);
    dispatcher_ = nullptr;
}

void InputState::BeginNextFrame()
{
    previousKeys_ = currentKeys_;
    previousButtons_ = currentButtons_;
    rawDeltaX_ = 0;
    rawDeltaY_ = 0;
    moveDeltaX_ = 0;
    moveDeltaY_ = 0;
    wheelDelta_ = 0.0f;
}

void InputState::ClearAll()
{
    currentKeys_.fill(false);
    previousKeys_.fill(false);
    currentButtons_.fill(false);
    previousButtons_.fill(false);
    rawDeltaX_ = 0;
    rawDeltaY_ = 0;
    moveDeltaX_ = 0;
    moveDeltaY_ = 0;
    hasMousePos_ = false;
    wheelDelta_ = 0.0f;
}

bool InputState::IsKeyDown(unsigned int code) const
{
    return code < KeyEvent::KEYCODE_MAX && currentKeys_[code];
}

bool InputState::WasKeyPressed(unsigned int code) const
{
    return code < KeyEvent::KEYCODE_MAX && currentKeys_[code] && !previousKeys_[code];
}

bool InputState::WasKeyReleased(unsigned int code) const
{
    return code < KeyEvent::KEYCODE_MAX && !currentKeys_[code] && previousKeys_[code];
}

bool InputState::IsMouseButtonDown(MouseButton button) const
{
    const auto idx = static_cast<size_t>(button);
    return idx < currentButtons_.size() && currentButtons_[idx];
}

bool InputState::WasMouseButtonPressed(MouseButton button) const
{
    const auto idx = static_cast<size_t>(button);
    return idx < currentButtons_.size() && currentButtons_[idx] && !previousButtons_[idx];
}

void InputState::OnKeyEvent(const KeyEvent& event)
{
    if (event.Code >= KeyEvent::KEYCODE_MAX)
        return;
    currentKeys_[event.Code] = (event.Type == KeyEvent::KeyDown);
}

void InputState::OnMouseEvent(const MouseEvent& event)
{
    switch (event.Type)
    {
    case MouseEvent::RawDelta:
        rawDeltaX_ += event.deltaX;
        rawDeltaY_ += event.deltaY;
        break;
    case MouseEvent::MouseMove:
        if (hasMousePos_)
        {
            moveDeltaX_ += event.xPos - lastMouseX_;
            moveDeltaY_ += event.yPos - lastMouseY_;
        }
        lastMouseX_ = event.xPos;
        lastMouseY_ = event.yPos;
        hasMousePos_ = true;
        break;
    case MouseEvent::LButtonDown:
        currentButtons_[0] = true;
        lastMouseX_ = event.xPos;
        lastMouseY_ = event.yPos;
        hasMousePos_ = true;
        break;
    case MouseEvent::LButtonUp:
        currentButtons_[0] = false;
        break;
    case MouseEvent::RButtonDown:
        currentButtons_[1] = true;
        lastMouseX_ = event.xPos;
        lastMouseY_ = event.yPos;
        hasMousePos_ = true;
        break;
    case MouseEvent::RButtonUp:
        currentButtons_[1] = false;
        break;
    case MouseEvent::MButtonDown:
        currentButtons_[2] = true;
        lastMouseX_ = event.xPos;
        lastMouseY_ = event.yPos;
        hasMousePos_ = true;
        break;
    case MouseEvent::MButtonUp:
        currentButtons_[2] = false;
        break;
    case MouseEvent::MouseWheel:
        wheelDelta_ += static_cast<float>(event.zDelta) / 120.0f;
        break;
    default:
        break;
    }
}

void InputState::OnWindowFocusLost()
{
    ClearAll();
}

} // namespace Aurora
