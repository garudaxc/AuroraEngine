#pragma once

#include "Scene/Input.h"

#include <array>

namespace Aurora
{

class InputState final : public KeyEventListener, public MouseEventListener, public FocusEventListener
{
public:
    enum class MouseButton : int
    {
        Left = 0,
        Right = 1,
        Middle = 2,
    };

    InputState() = default;
    ~InputState() override;

    void Attach(EventDispatcher* dispatcher);
    void Detach();

    // Call at the end of each frame after reading all per-frame deltas and edge states.
    void BeginNextFrame();
    void ClearAll();

    bool IsKeyDown(unsigned int code) const;
    bool WasKeyPressed(unsigned int code) const;
    bool WasKeyReleased(unsigned int code) const;

    bool IsMouseButtonDown(MouseButton button) const;
    bool WasMouseButtonPressed(MouseButton button) const;

    float RawDeltaX() const { return static_cast<float>(rawDeltaX_); }
    float RawDeltaY() const { return static_cast<float>(rawDeltaY_); }
    float MoveDeltaX() const { return static_cast<float>(moveDeltaX_); }
    float MoveDeltaY() const { return static_cast<float>(moveDeltaY_); }
    float WheelDelta() const { return wheelDelta_; }

    int MouseX() const { return lastMouseX_; }
    int MouseY() const { return lastMouseY_; }

    void OnKeyEvent(const KeyEvent& event) override;
    void OnMouseEvent(const MouseEvent& event) override;
    void OnWindowFocusLost() override;

private:
    EventDispatcher* dispatcher_ = nullptr;
    std::array<bool, KeyEvent::KEYCODE_MAX> currentKeys_{};
    std::array<bool, KeyEvent::KEYCODE_MAX> previousKeys_{};
    std::array<bool, 3> currentButtons_{};
    std::array<bool, 3> previousButtons_{};

    int rawDeltaX_ = 0;
    int rawDeltaY_ = 0;
    int moveDeltaX_ = 0;
    int moveDeltaY_ = 0;
    int lastMouseX_ = 0;
    int lastMouseY_ = 0;
    bool hasMousePos_ = false;
    float wheelDelta_ = 0.0f;
};

} // namespace Aurora
