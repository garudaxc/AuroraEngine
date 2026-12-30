#include "MobileControls.h"
#include "Core/SimulationControl.h"
#include "DemoSession.h"
#include "GuiTouch.h"
#include "Render/RHI/Renderer.h"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <utility>

namespace CharacterSample
{
namespace
{
using Aurora::TouchEvent;

struct Rect
{
    float x, y, w, h;
    bool Contains(float px, float py) const { return px >= x && px < x+w && py >= y && py < y+h; }
};

// Layout and hit tests use the same units even when a surface changes size.
struct Layout
{
    float scale, width, height;
    Layout()
    {
        unsigned w = 0, h = 0;
        if (Aurora::GRenderDevice) Aurora::GRenderDevice->GetFrameBufferSize(w, h);
        scale = std::max(.01f, std::min(w / 680.f, h / 400.f));
        width = w / scale;
        height = h / scale;
    }
    ImVec2 Pixel(float x, float y) const { return {x * scale, y * scale}; }
    Rect menu{24, 16, 192, 42}, camera{224, 16, 154, 42}, reset{386, 16, 80, 42};
    Rect actor{24, 66, 120, 42}, door{152, 66, 86, 42};
    Rect planar{24, 66, 192, 42};
    Rect Choice(int i) const { return {24 + (i%3)*196.f, 68 + (i/3)*52.f, 188, 46}; }
    ImVec2 Stick() const { return {108, height-100}; }
    ImVec2 Jump() const { return {width-88, height-88}; }
    ImVec2 Run() const { return {width-181, height-68}; }
};

template<class F> void EachDemo(F&& visit)
{
    int i = 0;
    for (const auto& group : DemoSession::Groups())
        for (const auto& mode : group.modes)
            visit(i++, mode.id);
}

float Distance(float x, float y, ImVec2 p) { return std::hypot(x-p.x, y-p.y); }
bool IsStudio(const DemoSession& demo) { return std::string_view(demo.Mode().id) == "studio-reflections"; }
}

void MobileControls::Reset()
{
    *this = {};
    Aurora::ImGuiTouch_Reset();
}

void MobileControls::Touch(const TouchEvent& event, const DemoSession& demo, bool walker)
{
    if (event.Type == TouchEvent::TouchCancel)
    {
        Reset();
        return;
    }
    const int id = event.PointerId;
    if (id < 0) return;
    if (demo.IsOcean())
        lastOceanTouch_ = std::chrono::steady_clock::now();
    if (event.Type == TouchEvent::TouchUp)
    {
        if (id == stick_.id) stick_ = {};
        if (id == sprint_) sprint_ = -1;
        if (id == look_.id) look_ = std::exchange(pinch_, Pointer{});
        if (id == pinch_.id) pinch_ = {};
        return;
    }

    Layout ui;
    const float x = event.xPos / ui.scale, y = event.yPos / ui.scale;
    if (event.Type == TouchEvent::TouchDown)
    {
        if (ui.menu.Contains(x, y))
        {
            menu_ = !menu_;
            return;
        }
        if (menu_)
        {
            EachDemo([&](int i, const char* name) {
                if (ui.Choice(i).Contains(x,y)) pending_.demo = name;
            });
            menu_ = false;
            return;
        }
        const bool inspection = demo.Mode().layout == DemoLayout::Inspection;
        if (ui.camera.Contains(x,y)) pending_.camera = true;
        else if (ui.reset.Contains(x,y)) pending_.reset = true;
        else if (inspection && ui.actor.Contains(x,y)) pending_.switchActor = true;
        else if (inspection && ui.door.Contains(x,y)) pending_.door = true;
        else if (IsStudio(demo) && ui.planar.Contains(x,y)) pending_.togglePlanar = !pending_.togglePlanar;
        else if (!walker && !demo.IsOcean() && Distance(x, y, ui.Jump()) <= 49) pending_.jump = true;
        else if (!walker && Distance(x, y, ui.Run()) <= 39) sprint_ = id;
        else if (stick_.id < 0 && Distance(x, y, ui.Stick()) <= 90) stick_.id = id;
        else if (look_.id < 0) look_ = {id, x, y};
        else if (pinch_.id < 0) pinch_ = {id, x, y};
    }
    if (id == stick_.id)
    {
        const float dx = x-ui.Stick().x, dy = y-ui.Stick().y;
        const float distance = std::hypot(dx,dy);
        const float factor = std::clamp((distance-7)/50, 0.f, 1.f) / std::max(1.f, distance);
        stick_ = {id, dx*factor, dy*factor};
    }
    else if (event.Type == TouchEvent::TouchMove && (id == look_.id || id == pinch_.id))
    {
        auto& point = id == look_.id ? look_ : pinch_;
        if (pinch_.id < 0)
        {
            pending_.yaw -= (x-point.x) * .006f;
            pending_.pitch += (y-point.y) * .006f;
        }
        else
        {
            const auto& other = id == look_.id ? pinch_ : look_;
            const ImVec2 anchor{other.x, other.y};
            pending_.zoom += (Distance(x, y, anchor) - Distance(point.x, point.y, anchor)) / 32;
        }
        point = {id, x, y};
    }
}

MobileControls::Frame MobileControls::Consume()
{
    // Simulation time is scaled, capped and can advance one step per command.
    // Count real frame intervals only, excluding screenshots and paused steps.
    using Clock = std::chrono::steady_clock;
    const auto now = Clock::now();
    if (Aurora::SimulationControl::Get().IsPaused())
        lastFrame_ = {};
    else
    {
        if (lastFrame_ != Clock::time_point{})
        {
            const auto ms = std::chrono::duration<float, std::milli>(now - lastFrame_).count();
            frameMs_ = frameMs_ > 0 ? .92f * frameMs_ + .08f * ms : ms;
        }
        lastFrame_ = now;
    }
    auto frame = std::exchange(pending_, Frame{});
    frame.forward = -stick_.y;
    frame.right = stick_.x;
    frame.sprint = sprint_ >= 0;
    return frame;
}

nlohmann::json MobileControls::Status() const
{
    return {{"forward", -stick_.y}, {"right", stick_.x}, {"sprint", sprint_ >= 0},
        {"looking", look_.id >= 0}, {"pinch", pinch_.id >= 0}, {"menu", menu_}};
}

void MobileControls::Draw(const DemoSession& demo, bool walker, bool planar, const std::string& error) const
{
    Layout ui;
    // The ocean is a clean full-screen view until touched. Keep the existing
    // menu, view cycling and camera controls available on device.
    if (demo.IsOcean() && !menu_ && error.empty() && stick_.id < 0 && look_.id < 0 && sprint_ < 0 &&
        std::chrono::steady_clock::now() - lastOceanTouch_ > std::chrono::seconds(3))
        return;
    auto* draw = ImGui::GetForegroundDrawList();
    auto* font = ImGui::GetFont();
    constexpr ImU32 bg = IM_COL32(10,21,32,192), accent = IM_COL32(88,218,209,255);
    constexpr ImU32 fg = IM_COL32(239,248,255,255), rim = IM_COL32(219,235,244,128);
    auto text = [&](float x, float y, const char* label, ImU32 color, float size = 15.f) {
        const float px = size * ui.scale;
        const auto extent = font->CalcTextSizeA(px, 10000, 0, label);
        auto p = ui.Pixel(x,y);
        p.x -= extent.x/2;
        p.y -= extent.y/2;
        draw->AddText(font, px, p, color, label);
    };
    auto button = [&](Rect r, const char* label, bool active = false) {
        draw->AddRectFilled(ui.Pixel(r.x,r.y), ui.Pixel(r.x+r.w,r.y+r.h), bg, 9*ui.scale);
        text(r.x+r.w/2, r.y+r.h/2, label, active ? accent : fg);
    };
    auto circle = [&](ImVec2 p, float radius, const char* label, bool active) {
        const auto center = ui.Pixel(p.x,p.y);
        draw->AddCircleFilled(center, radius*ui.scale, bg, 64);
        draw->AddCircle(center, radius*ui.scale, active ? accent : rim, 64, 1.5f*ui.scale);
        if (label) text(p.x, p.y, label, active ? accent : fg);
    };

    char label[64];
    std::snprintf(label, sizeof(label), "Menu   %s", IsStudio(demo) ? "Studio" : demo.Mode().id);
    button(ui.menu, label, true);
    std::snprintf(label, sizeof(label), "Camera   %zu / %zu", demo.view, demo.views.size());
    button(ui.camera, demo.view ? label : "Camera   Follow");
    button(ui.reset, "Reset");
    std::snprintf(label, sizeof(label), "%.0f FPS", 1000.f / std::max(frameMs_, 1.f));
    const bool paused = Aurora::SimulationControl::Get().IsPaused();
    button({ui.width-118, 16, 94, 42}, paused ? "Paused" : frameMs_ > 0 ? label : "Vulkan");
    if (menu_)
    {
        EachDemo([&](int i, const char* id) { button(ui.Choice(i), id, id == demo.Mode().id); });
    }
    else if (demo.Mode().layout == DemoLayout::Inspection)
    {
        button(ui.actor, walker ? "To human" : "To walker");
        button(ui.door, "Door");
    }
    else if (IsStudio(demo))
        button(ui.planar, planar ? "Planar reflection  ON" : "Planar reflection  OFF", planar);
    const auto stick = ui.Stick();
    circle(stick, 69, nullptr, stick_.id >= 0);
    draw->AddCircleFilled(ui.Pixel(stick.x+45*stick_.x, stick.y+45*stick_.y), 24*ui.scale,
        stick_.id >= 0 ? accent : rim, 48);
    if (!walker)
    {
        if (!demo.IsOcean())
            circle(ui.Jump(), 46, "Jump", true);
        circle(ui.Run(), 36, demo.IsOcean() ? "Fast" : "Run", sprint_ >= 0);
    }
    if (!error.empty())
        text(ui.width/2, ui.height-24, error.c_str(), IM_COL32(255,155,120,255), 12);
}
} // namespace CharacterSample
