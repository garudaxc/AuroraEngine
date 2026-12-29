#pragma once

#include "Math/Matrix.h"
#include <string>

namespace Aurora::HairSample
{
class HairMotion
{
public:
    bool enabled = true; // Physics toggle. The same head motion can be replayed without physics.
    bool paused = false;
    float wind = 0.f;
    int mode = 0;

    void Input(const Matrix4f& view = Matrix4f::LookAtRH(Vector3f::UNIT_Y));
    void Panel();
    // Mouse deltas in pixels at 1080p. A release returns the head to neutral.
    void Drag(float dx, float dy, bool down, const Matrix4f& view = Matrix4f::LookAtRH(Vector3f::UNIT_Y));

    // Interactive frames use Advance to schedule ticks. Batch replay calls Tick directly.
    unsigned Advance(float dt);
    void StepOnce();
    void Tick();
    float Time() const { return ticks_ / 120.f; }
    Matrix4f World() const;
    float Wind() const;
    void Reset();
    bool TakeReset();

private:
    void Rest();

    unsigned ticks_ = 0;
    double remainder_ = 0;
    bool step_ = false, reset_ = false, dragging_ = false;
    Vector3f angles_{0, 0, 0}; // Pitch, roll, yaw in degrees.
    Vector3f velocity_{0, 0, 0};
    Vector3f dragTarget_{0, 0, 0};
};

bool ValidateHairMotion(std::string& error);
} // namespace Aurora::HairSample
