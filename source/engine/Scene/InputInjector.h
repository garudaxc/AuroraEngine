#pragma once

#include "Scene/Input.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Aurora
{

bool ParseKeyCodeName(std::string_view name, unsigned int& outCode);

struct RecordedInputEvent
{
    std::uint64_t frameOffset = 0;
    std::string kind; // "key_down", "key_up", "mouse_move", "mouse_button", "mouse_wheel", "touch_down", "touch_move", "touch_up", "touch_cancel"
    unsigned int keyCode = 0;
    int button = 0;   // 0=left, 1=right, 2=middle
    int pointerId = 0;
    bool down = false;
    int x = 0;
    int y = 0;
    int zDelta = 0;
};

class InputInjector
{
public:
    static InputInjector& Get();

    InputInjector() = default;

    void ScheduleKeyHold(unsigned int code, int holdFrames, int delayFrames = 0);
    void ScheduleKeyTap(unsigned int code, int delayFrames = 0);
    void ScheduleMouseMove(int x, int y, int delayFrames = 0);
    void ScheduleMouseButton(int button, bool down, int x, int y, int delayFrames = 0);
    void ScheduleMouseDrag(int button, int x0, int y0, int x1, int y1, int frames, int delayFrames = 0);
    void ScheduleMouseWheel(float steps, int x, int y, int delayFrames = 0);
    void ScheduleTouchTap(int x, int y, int pointerId = 0, int delayFrames = 0);
    void ScheduleTouchDrag(int x0, int y0, int x1, int y1, int frames, int pointerId = 0, int delayFrames = 0);
    void ScheduleTouchPinch(int cx, int cy, int startDistance, int endDistance, int frames, int delayFrames = 0);

    void Clear(EventDispatcher* dispatcher);
    void TickFrame(EventDispatcher* dispatcher);

    void StartRecording(EventDispatcher* dispatcher);
    std::vector<RecordedInputEvent> StopRecording(EventDispatcher* dispatcher);
    bool IsRecording() const { return recording_; }

    void Replay(const std::vector<RecordedInputEvent>& events);
    void Reset(EventDispatcher* dispatcher = nullptr);

    std::size_t PendingCount() const { return pending_.size(); }
    std::uint64_t CurrentTick() const { return currentTick_; }

private:
    struct ScheduledEvent
    {
        std::uint64_t targetTick = 0;
        std::uint64_t sequence = 0;
        RecordedInputEvent data;
        bool fromReplay = false;
    };

    void Enqueue(std::uint64_t delayFrames, RecordedInputEvent data, bool fromReplay = false);
    void DispatchOne(EventDispatcher& dispatcher, const ScheduledEvent& scheduled);
    void OnObservedKey(const KeyEvent& event);
    void OnObservedMouse(const MouseEvent& event);
    void OnObservedTouch(const TouchEvent& event);

    std::uint64_t currentTick_ = 0;
    std::uint64_t nextSequence_ = 0;
    std::vector<ScheduledEvent> pending_;
    std::set<unsigned int> heldKeys_;
    std::set<int> heldButtons_;
    std::map<int, std::pair<int, int>> activeTouches_;
    int lastMouseX_ = 0;
    int lastMouseY_ = 0;

    bool recording_ = false;
    bool suppressRecording_ = false;
    std::uint64_t recordStartTick_ = 0;
    std::vector<RecordedInputEvent> recorded_;
};

} // namespace Aurora
