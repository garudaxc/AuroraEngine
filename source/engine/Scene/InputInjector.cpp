#include "Scene/InputInjector.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

namespace Aurora
{
namespace
{

std::string NormalizeKeyToken(std::string_view name)
{
    std::string out;
    out.reserve(name.size());
    for (char ch : name)
    {
        if (ch != ' ' && ch != '_' && ch != '-')
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

std::uint16_t ButtonEventType(int button, bool down)
{
    switch (button)
    {
    case 1: return down ? MouseEvent::RButtonDown : MouseEvent::RButtonUp;
    case 2: return down ? MouseEvent::MButtonDown : MouseEvent::MButtonUp;
    default: return down ? MouseEvent::LButtonDown : MouseEvent::LButtonUp;
    }
}

} // namespace

bool ParseKeyCodeName(std::string_view name, unsigned int& outCode)
{
    std::string key = NormalizeKeyToken(name);
    if (key.empty())
        return false;

    if (key.size() == 4 && key.compare(0, 3, "key") == 0)
        key = key.substr(3);
    else if (key.size() == 6 && key.compare(0, 5, "digit") == 0)
        key = key.substr(5);

    if (key.size() == 1)
    {
        const char ch = key[0];
        if (ch >= 'a' && ch <= 'z')
        {
            outCode = KeyEvent::KEYCODE_A + static_cast<unsigned int>(ch - 'a');
            return true;
        }
        if (ch >= '0' && ch <= '9')
        {
            outCode = KeyEvent::KEYCODE_0 + static_cast<unsigned int>(ch - '0');
            return true;
        }
    }

    if (key == "space") { outCode = KeyEvent::KEYCODE_SPACE; return true; }
    if (key == "shift") { outCode = KeyEvent::KEYCODE_SHIFT; return true; }
    if (key == "ctrl" || key == "control") { outCode = KeyEvent::KEYCODE_CONTROL; return true; }
    if (key == "alt" || key == "menu") { outCode = KeyEvent::KEYCODE_MENU; return true; }
    if (key == "tab") { outCode = KeyEvent::KEYCODE_TAB; return true; }
    if (key == "enter" || key == "return") { outCode = KeyEvent::KEYCODE_RETURN; return true; }
    if (key == "esc" || key == "escape") { outCode = KeyEvent::KEYCODE_ESCAPE; return true; }
    if (key == "backspace" || key == "back") { outCode = KeyEvent::KEYCODE_BACK; return true; }
    if (key == "delete" || key == "del") { outCode = KeyEvent::KEYCODE_DELETE; return true; }
    if (key == "insert" || key == "ins") { outCode = KeyEvent::KEYCODE_INSERT; return true; }
    if (key == "home") { outCode = KeyEvent::KEYCODE_HOME; return true; }
    if (key == "end") { outCode = KeyEvent::KEYCODE_END; return true; }
    if (key == "pageup" || key == "prior") { outCode = KeyEvent::KEYCODE_PRIOR; return true; }
    if (key == "pagedown" || key == "next") { outCode = KeyEvent::KEYCODE_NEXT; return true; }
    if (key == "up" || key == "arrowup") { outCode = KeyEvent::KEYCODE_UP; return true; }
    if (key == "down" || key == "arrowdown") { outCode = KeyEvent::KEYCODE_DOWN; return true; }
    if (key == "left" || key == "arrowleft") { outCode = KeyEvent::KEYCODE_LEFT; return true; }
    if (key == "right" || key == "arrowright") { outCode = KeyEvent::KEYCODE_RIGHT; return true; }

    if (key.size() >= 2 && key[0] == 'f')
    {
        unsigned int fn = 0;
        for (std::size_t i = 1; i < key.size(); ++i)
        {
            if (key[i] < '0' || key[i] > '9')
                return false;
            fn = fn * 10u + static_cast<unsigned int>(key[i] - '0');
        }
        if (fn >= 1 && fn <= 12)
        {
            outCode = KeyEvent::KEYCODE_F1 + (fn - 1);
            return true;
        }
    }

    return false;
}

InputInjector& InputInjector::Get()
{
    static InputInjector instance;
    return instance;
}

void InputInjector::Enqueue(std::uint64_t delayFrames, RecordedInputEvent data, bool fromReplay)
{
    pending_.push_back(ScheduledEvent{
        currentTick_ + delayFrames,
        nextSequence_++,
        std::move(data),
        fromReplay,
    });
}

void InputInjector::ScheduleKeyHold(unsigned int code, int holdFrames, int delayFrames)
{
    if (code >= KeyEvent::KEYCODE_MAX)
        return;
    const std::uint64_t delay = delayFrames > 0 ? static_cast<std::uint64_t>(delayFrames) : 0ull;
    const std::uint64_t hold = holdFrames > 1 ? static_cast<std::uint64_t>(holdFrames) : 1ull;

    RecordedInputEvent down{};
    down.kind = "key_down";
    down.keyCode = code;
    down.down = true;
    Enqueue(delay, std::move(down));

    RecordedInputEvent up{};
    up.kind = "key_up";
    up.keyCode = code;
    up.down = false;
    Enqueue(delay + hold, std::move(up));
}

void InputInjector::ScheduleKeyTap(unsigned int code, int delayFrames)
{
    ScheduleKeyHold(code, 1, delayFrames);
}

void InputInjector::ScheduleMouseMove(int x, int y, int delayFrames)
{
    const std::uint64_t delay = delayFrames > 0 ? static_cast<std::uint64_t>(delayFrames) : 0ull;
    RecordedInputEvent move{};
    move.kind = "mouse_move";
    move.x = x;
    move.y = y;
    Enqueue(delay, std::move(move));
}

void InputInjector::ScheduleMouseButton(int button, bool down, int x, int y, int delayFrames)
{
    const int clampedButton = std::clamp(button, 0, 2);
    const std::uint64_t delay = delayFrames > 0 ? static_cast<std::uint64_t>(delayFrames) : 0ull;
    RecordedInputEvent ev{};
    ev.kind = "mouse_button";
    ev.button = clampedButton;
    ev.down = down;
    ev.x = x;
    ev.y = y;
    Enqueue(delay, std::move(ev));
}

void InputInjector::ScheduleMouseDrag(int button, int x0, int y0, int x1, int y1, int frames, int delayFrames)
{
    const int clampedButton = std::clamp(button, 0, 2);
    const int steps = std::max(1, frames);
    const std::uint64_t delay = delayFrames > 0 ? static_cast<std::uint64_t>(delayFrames) : 0ull;

    ScheduleMouseButton(clampedButton, true, x0, y0, static_cast<int>(delay));
    for (int k = 1; k <= steps; ++k)
    {
        const double t = static_cast<double>(k) / static_cast<double>(steps);
        const int x = static_cast<int>(std::lround(static_cast<double>(x0) + (static_cast<double>(x1 - x0) * t)));
        const int y = static_cast<int>(std::lround(static_cast<double>(y0) + (static_cast<double>(y1 - y0) * t)));
        ScheduleMouseMove(x, y, static_cast<int>(delay + static_cast<std::uint64_t>(k)));
    }
    // Release one frame after the last move so listeners still see IsMouseButtonDown == true during the final delta.
    ScheduleMouseButton(clampedButton, false, x1, y1, static_cast<int>(delay + static_cast<std::uint64_t>(steps) + 1));
}

void InputInjector::ScheduleMouseWheel(float steps, int x, int y, int delayFrames)
{
    const std::uint64_t delay = delayFrames > 0 ? static_cast<std::uint64_t>(delayFrames) : 0ull;
    RecordedInputEvent wheel{};
    wheel.kind = "mouse_wheel";
    wheel.x = x;
    wheel.y = y;
    wheel.zDelta = static_cast<int>(std::lround(static_cast<double>(steps) * 120.0));
    Enqueue(delay, std::move(wheel));
}

void InputInjector::ScheduleTouchTap(int x, int y, int pointerId, int delayFrames)
{
    const std::uint64_t delay = delayFrames > 0 ? static_cast<std::uint64_t>(delayFrames) : 0ull;
    RecordedInputEvent down{};
    down.kind = "touch_down";
    down.pointerId = pointerId;
    down.down = true;
    down.x = x;
    down.y = y;
    Enqueue(delay, std::move(down));

    RecordedInputEvent up{};
    up.kind = "touch_up";
    up.pointerId = pointerId;
    up.down = false;
    up.x = x;
    up.y = y;
    Enqueue(delay + 1ull, std::move(up));
}

void InputInjector::ScheduleTouchDrag(int x0, int y0, int x1, int y1, int frames, int pointerId, int delayFrames)
{
    const int steps = std::max(1, frames);
    const std::uint64_t delay = delayFrames > 0 ? static_cast<std::uint64_t>(delayFrames) : 0ull;

    RecordedInputEvent down{};
    down.kind = "touch_down";
    down.pointerId = pointerId;
    down.down = true;
    down.x = x0;
    down.y = y0;
    Enqueue(delay, std::move(down));

    for (int k = 1; k <= steps; ++k)
    {
        const double t = static_cast<double>(k) / static_cast<double>(steps);
        RecordedInputEvent move{};
        move.kind = "touch_move";
        move.pointerId = pointerId;
        move.down = true;
        move.x = static_cast<int>(std::lround(static_cast<double>(x0) + (static_cast<double>(x1 - x0) * t)));
        move.y = static_cast<int>(std::lround(static_cast<double>(y0) + (static_cast<double>(y1 - y0) * t)));
        Enqueue(delay + static_cast<std::uint64_t>(k), std::move(move));
    }

    RecordedInputEvent up{};
    up.kind = "touch_up";
    up.pointerId = pointerId;
    up.down = false;
    up.x = x1;
    up.y = y1;
    Enqueue(delay + static_cast<std::uint64_t>(steps) + 1ull, std::move(up));
}

void InputInjector::ScheduleTouchPinch(int cx, int cy, int startDistance, int endDistance, int frames, int delayFrames)
{
    const int steps = std::max(1, frames);
    const std::uint64_t delay = delayFrames > 0 ? static_cast<std::uint64_t>(delayFrames) : 0ull;
    const double startHalf = 0.5 * static_cast<double>(std::max(1, startDistance));
    const double endHalf = 0.5 * static_cast<double>(std::max(1, endDistance));

    auto enqueuePair = [this](std::uint64_t frameDelay, const char* kind, bool down, int cx_, int cy_, double half) {
        const int xLeft = static_cast<int>(std::lround(static_cast<double>(cx_) - half));
        const int xRight = static_cast<int>(std::lround(static_cast<double>(cx_) + half));
        RecordedInputEvent ev0{};
        ev0.kind = kind;
        ev0.pointerId = 0;
        ev0.down = down;
        ev0.x = xLeft;
        ev0.y = cy_;
        Enqueue(frameDelay, std::move(ev0));

        RecordedInputEvent ev1{};
        ev1.kind = kind;
        ev1.pointerId = 1;
        ev1.down = down;
        ev1.x = xRight;
        ev1.y = cy_;
        Enqueue(frameDelay, std::move(ev1));
    };

    enqueuePair(delay, "touch_down", true, cx, cy, startHalf);
    for (int k = 1; k <= steps; ++k)
    {
        const double t = static_cast<double>(k) / static_cast<double>(steps);
        const double half = startHalf + (endHalf - startHalf) * t;
        enqueuePair(delay + static_cast<std::uint64_t>(k), "touch_move", true, cx, cy, half);
    }
    enqueuePair(delay + static_cast<std::uint64_t>(steps) + 1ull, "touch_up", false, cx, cy, endHalf);
}

void InputInjector::DispatchOne(EventDispatcher& dispatcher, const ScheduledEvent& scheduled)
{
    const RecordedInputEvent& ev = scheduled.data;
    const bool previousSuppress = suppressRecording_;
    if (scheduled.fromReplay)
        suppressRecording_ = true;

    if (ev.kind == "key_down")
    {
        KeyEvent key{};
        key.Type = KeyEvent::KeyDown;
        key.Code = ev.keyCode;
        heldKeys_.insert(ev.keyCode);
        dispatcher.InjectKeyEvent(key);
    }
    else if (ev.kind == "key_up")
    {
        KeyEvent key{};
        key.Type = KeyEvent::KeyUp;
        key.Code = ev.keyCode;
        heldKeys_.erase(ev.keyCode);
        dispatcher.InjectKeyEvent(key);
    }
    else if (ev.kind == "mouse_move")
    {
        MouseEvent mouse{};
        mouse.Type = MouseEvent::MouseMove;
        mouse.xPos = ev.x;
        mouse.yPos = ev.y;
        lastMouseX_ = ev.x;
        lastMouseY_ = ev.y;
        dispatcher.InjectMouseEvent(mouse);
    }
    else if (ev.kind == "mouse_button")
    {
        MouseEvent mouse{};
        mouse.Type = ButtonEventType(ev.button, ev.down);
        mouse.xPos = ev.x;
        mouse.yPos = ev.y;
        lastMouseX_ = ev.x;
        lastMouseY_ = ev.y;
        if (ev.down)
            heldButtons_.insert(ev.button);
        else
            heldButtons_.erase(ev.button);
        dispatcher.InjectMouseEvent(mouse);
    }
    else if (ev.kind == "mouse_wheel")
    {
        MouseEvent mouse{};
        mouse.Type = MouseEvent::MouseWheel;
        mouse.xPos = ev.x;
        mouse.yPos = ev.y;
        mouse.zDelta = ev.zDelta;
        dispatcher.InjectMouseEvent(mouse);
    }
    else if (ev.kind == "touch_down")
    {
        TouchEvent touch{};
        touch.Type = TouchEvent::TouchDown;
        touch.PointerId = static_cast<int32>(ev.pointerId);
        touch.xPos = static_cast<float>(ev.x);
        touch.yPos = static_cast<float>(ev.y);
        activeTouches_[ev.pointerId] = {ev.x, ev.y};
        dispatcher.InjectTouchEvent(touch);
    }
    else if (ev.kind == "touch_move")
    {
        TouchEvent touch{};
        touch.Type = TouchEvent::TouchMove;
        touch.PointerId = static_cast<int32>(ev.pointerId);
        touch.xPos = static_cast<float>(ev.x);
        touch.yPos = static_cast<float>(ev.y);
        activeTouches_[ev.pointerId] = {ev.x, ev.y};
        dispatcher.InjectTouchEvent(touch);
    }
    else if (ev.kind == "touch_up")
    {
        TouchEvent touch{};
        touch.Type = TouchEvent::TouchUp;
        touch.PointerId = static_cast<int32>(ev.pointerId);
        touch.xPos = static_cast<float>(ev.x);
        touch.yPos = static_cast<float>(ev.y);
        activeTouches_.erase(ev.pointerId);
        dispatcher.InjectTouchEvent(touch);
    }
    else if (ev.kind == "touch_cancel")
    {
        TouchEvent touch{};
        touch.Type = TouchEvent::TouchCancel;
        touch.PointerId = static_cast<int32>(ev.pointerId);
        touch.xPos = static_cast<float>(ev.x);
        touch.yPos = static_cast<float>(ev.y);
        activeTouches_.erase(ev.pointerId);
        dispatcher.InjectTouchEvent(touch);
    }

    suppressRecording_ = previousSuppress;
}

void InputInjector::Clear(EventDispatcher* dispatcher)
{
    pending_.clear();
    if (dispatcher)
    {
        const bool previousSuppress = suppressRecording_;
        suppressRecording_ = true;
        for (unsigned int code : heldKeys_)
        {
            KeyEvent key{};
            key.Type = KeyEvent::KeyUp;
            key.Code = code;
            dispatcher->InjectKeyEvent(key);
        }
        for (int button : heldButtons_)
        {
            MouseEvent mouse{};
            mouse.Type = ButtonEventType(button, false);
            mouse.xPos = lastMouseX_;
            mouse.yPos = lastMouseY_;
            dispatcher->InjectMouseEvent(mouse);
        }
        for (const auto& [pointerId, pos] : activeTouches_)
        {
            TouchEvent touch{};
            touch.Type = TouchEvent::TouchCancel;
            touch.PointerId = static_cast<int32>(pointerId);
            touch.xPos = static_cast<float>(pos.first);
            touch.yPos = static_cast<float>(pos.second);
            dispatcher->InjectTouchEvent(touch);
        }
        suppressRecording_ = previousSuppress;
    }
    heldKeys_.clear();
    heldButtons_.clear();
    activeTouches_.clear();
}

void InputInjector::TickFrame(EventDispatcher* dispatcher)
{
    if (dispatcher && !pending_.empty())
    {
        std::vector<ScheduledEvent> due;
        std::vector<ScheduledEvent> remaining;
        remaining.reserve(pending_.size());
        for (auto& item : pending_)
        {
            if (item.targetTick <= currentTick_)
                due.push_back(std::move(item));
            else
                remaining.push_back(std::move(item));
        }
        pending_ = std::move(remaining);

        std::sort(due.begin(), due.end(), [](const ScheduledEvent& a, const ScheduledEvent& b) {
            if (a.targetTick != b.targetTick)
                return a.targetTick < b.targetTick;
            return a.sequence < b.sequence;
        });

        for (const auto& item : due)
            DispatchOne(*dispatcher, item);
    }

    ++currentTick_;
}

void InputInjector::OnObservedKey(const KeyEvent& event)
{
    if (!recording_ || suppressRecording_)
        return;
    RecordedInputEvent rec{};
    rec.frameOffset = currentTick_ >= recordStartTick_ ? (currentTick_ - recordStartTick_) : 0ull;
    rec.kind = (event.Type == KeyEvent::KeyDown) ? "key_down" : "key_up";
    rec.keyCode = event.Code;
    rec.down = (event.Type == KeyEvent::KeyDown);
    recorded_.push_back(std::move(rec));
}

void InputInjector::OnObservedMouse(const MouseEvent& event)
{
    if (!recording_ || suppressRecording_)
        return;
    RecordedInputEvent rec{};
    rec.frameOffset = currentTick_ >= recordStartTick_ ? (currentTick_ - recordStartTick_) : 0ull;
    rec.x = event.xPos;
    rec.y = event.yPos;
    switch (event.Type)
    {
    case MouseEvent::MouseMove:
        rec.kind = "mouse_move";
        break;
    case MouseEvent::LButtonDown:
        rec.kind = "mouse_button"; rec.button = 0; rec.down = true;
        break;
    case MouseEvent::LButtonUp:
        rec.kind = "mouse_button"; rec.button = 0; rec.down = false;
        break;
    case MouseEvent::RButtonDown:
        rec.kind = "mouse_button"; rec.button = 1; rec.down = true;
        break;
    case MouseEvent::RButtonUp:
        rec.kind = "mouse_button"; rec.button = 1; rec.down = false;
        break;
    case MouseEvent::MButtonDown:
        rec.kind = "mouse_button"; rec.button = 2; rec.down = true;
        break;
    case MouseEvent::MButtonUp:
        rec.kind = "mouse_button"; rec.button = 2; rec.down = false;
        break;
    case MouseEvent::MouseWheel:
        rec.kind = "mouse_wheel"; rec.zDelta = event.zDelta;
        break;
    default:
        return;
    }
    recorded_.push_back(std::move(rec));
}

void InputInjector::OnObservedTouch(const TouchEvent& event)
{
    if (!recording_ || suppressRecording_)
        return;
    RecordedInputEvent rec{};
    rec.frameOffset = currentTick_ >= recordStartTick_ ? (currentTick_ - recordStartTick_) : 0ull;
    rec.pointerId = static_cast<int>(event.PointerId);
    rec.x = static_cast<int>(std::lround(event.xPos));
    rec.y = static_cast<int>(std::lround(event.yPos));
    switch (event.Type)
    {
    case TouchEvent::TouchDown:
        rec.kind = "touch_down"; rec.down = true;
        break;
    case TouchEvent::TouchMove:
        rec.kind = "touch_move"; rec.down = true;
        break;
    case TouchEvent::TouchUp:
        rec.kind = "touch_up"; rec.down = false;
        break;
    case TouchEvent::TouchCancel:
        rec.kind = "touch_cancel"; rec.down = false;
        break;
    default:
        return;
    }
    recorded_.push_back(std::move(rec));
}

void InputInjector::StartRecording(EventDispatcher* dispatcher)
{
    recorded_.clear();
    recordStartTick_ = currentTick_;
    recording_ = true;
    if (dispatcher)
    {
        dispatcher->SetKeyObserver([this](const KeyEvent& ev) { OnObservedKey(ev); });
        dispatcher->SetMouseObserver([this](const MouseEvent& ev) { OnObservedMouse(ev); });
        dispatcher->SetTouchObserver([this](const TouchEvent& ev) { OnObservedTouch(ev); });
    }
}

std::vector<RecordedInputEvent> InputInjector::StopRecording(EventDispatcher* dispatcher)
{
    recording_ = false;
    if (dispatcher)
    {
        dispatcher->SetKeyObserver({});
        dispatcher->SetMouseObserver({});
        dispatcher->SetTouchObserver({});
    }
    std::vector<RecordedInputEvent> out = std::move(recorded_);
    recorded_.clear();
    return out;
}

void InputInjector::Replay(const std::vector<RecordedInputEvent>& events)
{
    for (const auto& ev : events)
        Enqueue(ev.frameOffset, ev, true);
}

void InputInjector::Reset(EventDispatcher* dispatcher)
{
    recording_ = false;
    recorded_.clear();
    if (dispatcher)
    {
        dispatcher->SetKeyObserver({});
        dispatcher->SetMouseObserver({});
        dispatcher->SetTouchObserver({});
    }
    Clear(dispatcher);
    currentTick_ = 0;
    nextSequence_ = 0;
    lastMouseX_ = 0;
    lastMouseY_ = 0;
    suppressRecording_ = false;
}

} // namespace Aurora
