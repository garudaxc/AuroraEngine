#pragma once

#include "Scene/Input.h"
#include "tinygltf/json.hpp"

#include <chrono>
#include <string>

namespace CharacterSample
{
struct DemoSession;

// The stick, camera and sprint each own their pointer until it is released.
// Button presses and drag deltas are consumed by simulation, never by readback.
class MobileControls
{
public:
    struct Frame
    {
        float forward = 0, right = 0, yaw = 0, pitch = 0, zoom = 0;
        bool jump = false, sprint = false, reset = false, camera = false;
        bool switchActor = false, door = false, togglePlanar = false;
        std::string demo;
    };

    void Reset();
    void Touch(const Aurora::TouchEvent& event, const DemoSession& demo, bool walker);
    Frame Consume();
    void Draw(const DemoSession& demo, bool walker, bool planar, const std::string& error) const;
    nlohmann::json Status() const;

private:
    struct Pointer
    {
        int id = -1;
        float x = 0, y = 0;
    };

    Pointer stick_, look_, pinch_;
    int sprint_ = -1;
    bool menu_ = false;
    Frame pending_;
    std::chrono::steady_clock::time_point lastFrame_{};
    std::chrono::steady_clock::time_point lastOceanTouch_{};
    float frameMs_ = 0;
};
} // namespace CharacterSample
