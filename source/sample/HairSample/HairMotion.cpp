#include "HairMotion.h"
#include "Render/RHI/Gui.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Aurora::HairSample
{
namespace
{
enum MotionMode { Manual, Turn, Nod, Tilt, Whip, Gusts, Combined };
const Vector3f Pivot(0.f, -.012f, 1.20f);
constexpr float Step = 1.f / 120.f;

Vector3f Script(int mode, float t)
{
    const float phase = 2.f * Mathf::PI * t;
    switch (mode)
    {
    case Turn: return {0, 0, 32.f * std::sin(.55f * phase)};
    case Nod: return {16.f * std::sin(.8f * phase), 0, 0};
    case Tilt: return {0, 14.f * std::sin(.5f * phase), 0};
    case Whip:
    {
        // Wind up, reverse quickly, then leave a quiet interval for the hair to settle.
        const float u = std::fmod(t, 2.4f);
        return {0, 0, u < .42f ? -26.f : u < 1.05f ? 38.f : 0.f};
    }
    case Combined:
        return {12.f * std::sin(.75f * phase), 9.f * std::sin(.4f * phase), 30.f * std::sin(.55f * phase)};
    default: return Vector3f::ZERO;
    }
}

// Exact critically damped spring over one tick. Limit the error applied in one go
// so fast cursor jumps and scripted reversals don't teleport the scalp.
void Follow(float& x, float& v, float target, float rate)
{
    const float delta = std::clamp(x - target, -20.f, 20.f);
    const float decay = std::exp(-rate * Step);
    const float c = (v + rate * delta) * Step;
    x += (delta + c) * decay - delta;
    v = (v - rate * c) * decay;
    if (std::abs(x - target) < .0001f && std::abs(v) < .002f)
    {
        x = target;
        v = 0;
    }
}
} // namespace

void HairMotion::Drag(float dx, float dy, bool down, const Matrix4f& view)
{
    if (down)
    {
        if (!dragging_)
        {
            mode = Manual;
            dragTarget_ = angles_;
        }
        // View columns are world-space screen axes. A rightward pull spins
        // around screen up, a downward pull around screen right.
        const Vector3f right(view._11, view._21, view._31);
        const Vector3f up(view._12, view._22, view._32);
        dragTarget_ += (up * dx + right * dy) * .20f;
        dragTarget_.x = std::clamp(dragTarget_.x, -16.f, 16.f);
        dragTarget_.y = std::clamp(dragTarget_.y, -14.f, 14.f);
        dragTarget_.z = std::clamp(dragTarget_.z, -32.f, 32.f);
    }
    dragging_ = down;
}

void HairMotion::StepOnce()
{
    paused = true;
    step_ = true;
}

void HairMotion::Rest()
{
    mode = Manual;
    wind = 0;
    Reset();
}

void HairMotion::Input(const Matrix4f& view)
{
    const auto& io = ImGui::GetIO();
    if (!io.WantCaptureKeyboard)
    {
        if (ImGui::IsKeyPressed('P', false)) paused = !paused;
        if (ImGui::IsKeyPressed('N', false)) StepOnce();
        if (ImGui::IsKeyPressed('T', false)) Rest();
        if (ImGui::IsKeyPressed('B', false)) { enabled = !enabled; reset_ = true; }
    }

    // Only start drags on a fresh click outside the panel. Ignore the delta
    // of the click itself, which may include cursor travel before the press.
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.WantCaptureMouse)
        Drag(0, 0, true, view);
    else if (dragging_)
    {
        const float scale = 1080.f / (std::max)(360.f, io.DisplaySize.y);
        Drag(io.MouseDelta.x * scale, io.MouseDelta.y * scale,
             ImGui::IsMouseDown(ImGuiMouseButton_Left) && !io.WantCaptureMouse, view);
    }
}

void HairMotion::Panel()
{
    ImGui::Separator();
    if (ImGui::Checkbox("Hair physics  [B]", &enabled)) reset_ = true;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::Combo("##motion", &mode, "Manual - drag LMB\0Turn\0Nod\0Tilt\0Whip\0Wind\0Combined\0"))
        Reset();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.3f);
    if (ImGui::SliderFloat("Wind X", &wind, -1.f, 1.f, "%.2f"))
        wind = std::clamp(wind, -1.f, 1.f);
    if (ImGui::Button(paused ? "Play P" : "Pause P")) paused = !paused;
    ImGui::SameLine();
    if (ImGui::Button("Step N")) StepOnce();
    ImGui::SameLine();
    if (ImGui::Button("Rest T")) Rest();
}

unsigned HairMotion::Advance(float dt)
{
    if (std::exchange(step_, false)) return 1;
    if (paused || !(dt > 0) || !std::isfinite(dt)) return 0;
    // Keep the sub-tick phase but discard whole ticks beyond the catch-up budget.
    const double due = remainder_ + static_cast<double>(dt) * 120.0;
    const double whole = std::floor(due);
    remainder_ = due - whole;
    return static_cast<unsigned>((std::min)(whole, 4.0));
}

void HairMotion::Tick()
{
    ++ticks_;
    const Vector3f target = dragging_ ? dragTarget_ : Script(mode, Time());
    const float rate = dragging_ ? 32.f : mode == Manual ? 16.f : 42.f;
    Follow(angles_.x, velocity_.x, target.x, rate);
    Follow(angles_.y, velocity_.y, target.y, rate);
    Follow(angles_.z, velocity_.z, target.z, rate);
}

Matrix4f HairMotion::World() const
{
    const Vector3f r = angles_ * Mathf::DEG_TO_RAD;
    return Matrix4f::Translate(-Pivot) * Matrix4f::RotateY(r.y) * Matrix4f::RotateX(r.x)
         * Matrix4f::RotateZ(r.z) * Matrix4f::Translate(Pivot);
}

float HairMotion::Wind() const
{
    if (mode != Gusts && mode != Combined) return std::clamp(wind, -1.f, 1.f);
    const float phase = 2.f * Mathf::PI * Time();
    return std::clamp(wind + .72f * std::sin(.4f * phase) + .24f * std::sin(1.25f * phase), -1.f, 1.f);
}

void HairMotion::Reset()
{
    ticks_ = 0;
    remainder_ = 0;
    step_ = dragging_ = false;
    angles_ = velocity_ = dragTarget_ = Vector3f::ZERO;
    reset_ = true;
}

bool HairMotion::TakeReset()
{
    return std::exchange(reset_, false);
}

bool ValidateHairMotion(std::string& error)
{
    const auto fail = [&](const char* reason) { error = reason; return false; };
    const auto neutral = [](const Matrix4f& world) {
        return std::equal(world.m, world.m + 16, Matrix4f::IDENTITY.m);
    };
    HairMotion m;
    if (m.Advance(.5f * Step) || m.Advance(.5f * Step) != 1 || m.Advance(1.f) != 4 || m.Advance(0) != 0)
        return fail("Invalid hair fixed-step accumulator or catch-up limit.");
    m.StepOnce();
    if (!m.paused || m.Advance(1.f) != 1 || m.Advance(1.f) != 0 || m.Time() != 0)
        return fail("Hair single step should schedule exactly one tick while paused.");
    m.paused = false;
    m.Tick();
    if (!neutral(m.World()) || m.Wind() != 0) return fail("Head must start in the authored pose.");
    m.Drag(500, -500, true);
    m.Tick();
    if (!(m.World()._21 < 0 && m.World()._21 > -.05f)) return fail("Head drag should ease into the turn.");
    for (int i = 0; i < 90; ++i) m.Tick();
    const Matrix4f held = m.World();
    if (!(held._21 < -.45f && held._21 > -.54f && held._23 > .25f && held._23 < .28f))
        return fail("Head drag axes or angular limits are incorrect.");
    m.Drag(0, 0, false);
    for (int i = 0; i < 180; ++i) m.Tick();
    if (!neutral(m.World())) return fail("Head should return exactly to rest after release.");
    m.Drag(0, 500, true, Matrix4f::LookAtRH(-Vector3f::UNIT_X));
    for (int i = 0; i < 90; ++i) m.Tick();
    if (!(m.World()._31 < -.23f && m.World()._31 > -.25f))
        return fail("Dragging down in profile should roll the head about the screen-right axis.");

    for (int mode = Turn; mode <= Combined; ++mode)
    {
        m.mode = mode;
        m.Reset();
        if (!m.TakeReset() || m.TakeReset() || !neutral(m.World()) || m.Time() != 0)
            return fail("Hair motion reset must clear the pose and signal once.");
        bool moved = false, windy = false;
        for (int i = 0; i < 300; ++i)
        {
            m.Tick();
            const Matrix4f world = m.World();
            if (!((Pivot * world - Pivot).Length() < .000001f && std::abs(m.Wind()) <= 1.f))
                return fail("Script moved the neck pivot or exceeded the wind limit.");
            moved |= !neutral(world);
            windy |= std::abs(m.Wind()) > .1f;
        }
        if (moved != (mode != Gusts) || windy != (mode == Gusts || mode == Combined))
            return fail("Script did not activate the requested head motion and wind.");
    }
    return true;
}
} // namespace Aurora::HairSample
