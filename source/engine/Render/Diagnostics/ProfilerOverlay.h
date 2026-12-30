#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace Aurora
{

struct ProfilerOverlayLayout
{
    float viewportX = 0.0f;
    float viewportY = 0.0f;
    float viewportWidth = 0.0f;
    float viewportHeight = 0.0f;
    float dpiScale = 1.0f;
};

// ImGui v1.75 performance profiling overlay controlled via prof.OverlayMode / stat commands.
// Mode 0: Off, Mode 1: Compact HUD, Mode 2: Full Profiler Window.
class ProfilerOverlay
{
public:
    void Draw(const ProfilerOverlayLayout& layout);
    bool IsVisible() const { return visible_; }
    bool ContainsPoint(float x, float y, float padding = 0.0f) const;

private:
    void DrawCompactHud(const ProfilerOverlayLayout& layout);
    void DrawFullWindow(const ProfilerOverlayLayout& layout);
    void DrawFrameHistoryGraph(float width, float height, std::uint64_t activeFrameIndex);
    void DrawCpuTab(const struct FrameSnapshot& frame, float dpiScale);
    void DrawFlameTimeline(const struct FrameSnapshot& frame, float width, float dpiScale);
    void DrawHierarchyTable(const struct FrameSnapshot& frame, float dpiScale);
    void DrawHotspotsTable(const struct FrameSnapshot& frame, float dpiScale);
    void DrawRenderTab(const struct FrameSnapshot& frame, float dpiScale);
    void DrawSystemTab(const struct FrameSnapshot& frame);

    std::optional<std::uint64_t> selectedFrameIndex_;
    int cpuViewMode_ = 0; // 0 = Hierarchy, 1 = Flat Hotspots
    int sortColumn_ = 1;  // 0 = Name, 1 = Self, 2 = Incl, 3 = Avg, 4 = Peak, 5 = Calls, 6 = Draws, 7 = Tris
    bool sortDescending_ = true;
    std::array<float, 4> lastRect_{}; // minX, minY, maxX, maxY
    bool visible_ = false;
};

} // namespace Aurora
