#include "Render/Diagnostics/GizmoDraw.h"

#include "Math/MathFunction.h"
#include "imgui.h"
#include "ImGuizmo/ImGuizmo.h"

#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{

constexpr ImU32 AxisColors[] = {IM_COL32(255, 102, 102, 255), IM_COL32(116, 222, 129, 255),
    IM_COL32(108, 164, 255, 255)};
constexpr const char* AxisLabels[] = {"X", "Y", "Z"};

Vector4f ClipPoint(const Vector3f& point, const Matrix4f& viewProjection)
{
    Vector4f clip;
    Vector4Transform(clip, Vector4f(point.x, point.y, point.z, 1.0f), viewProjection);
    return clip;
}

bool IsFinite(const Vector4f& clip)
{
    return std::isfinite(clip.x) && std::isfinite(clip.y) && std::isfinite(clip.z) && std::isfinite(clip.w);
}

bool IsVisible(const Vector4f& clip)
{
    return IsFinite(clip) && clip.w > 0.0f && clip.z >= 0.0f && clip.z <= clip.w &&
        std::abs(clip.x) <= clip.w && std::abs(clip.y) <= clip.w;
}

ImVec2 Project(const Vector4f& clip, const GizmoViewport& viewport)
{
    return {viewport.x + (0.5f + 0.5f * clip.x / clip.w) * viewport.width,
        viewport.y + (0.5f - 0.5f * clip.y / clip.w) * viewport.height};
}

bool ProjectSegment(Vector4f from, Vector4f to, const GizmoViewport& viewport, ImVec2& start, ImVec2& end)
{
    if (!IsFinite(from) || !IsFinite(to))
        return false;

    const float fromPlanes[] = {from.w + from.x, from.w - from.x, from.w + from.y, from.w - from.y,
        from.z, from.w - from.z};
    const float toPlanes[] = {to.w + to.x, to.w - to.x, to.w + to.y, to.w - to.y, to.z, to.w - to.z};
    float first = 0.0f, last = 1.0f;
    for (int i = 0; i < 6; ++i)
    {
        const float a = fromPlanes[i], b = toPlanes[i];
        if (a < 0.0f && b < 0.0f)
            return false;
        if (a < 0.0f)
            first = (std::max)(first, a / (a - b));
        else if (b < 0.0f)
            last = (std::min)(last, a / (a - b));
    }
    const auto delta = to - from;
    to = from + delta * last;
    from += delta * first;
    if (first >= last || from.w <= 0.0f || to.w <= 0.0f)
        return false;
    start = Project(from, viewport);
    end = Project(to, viewport);
    return true;
}

} // namespace

GizmoDraw::GizmoDraw(ImDrawList& draw, const GizmoViewport& viewport, const Matrix4f& viewProjection)
    : draw_(draw), viewport_(viewport), viewProjection_(viewProjection)
{
    draw_.PushClipRect({viewport_.x, viewport_.y},
        {viewport_.x + viewport_.width, viewport_.y + viewport_.height}, true);
}

GizmoDraw::~GizmoDraw()
{
    draw_.PopClipRect();
}

void GizmoDraw::Bone(const Vector3f& from, const Vector3f& to, std::uint32_t color, float thickness)
{
    ImVec2 start, end;
    if (!ProjectSegment(ClipPoint(from, viewProjection_), ClipPoint(to, viewProjection_), viewport_, start, end))
        return;
    const float dx = end.x - start.x, dy = end.y - start.y;
    const float length = std::hypot(dx, dy);
    if (length < 3.0f * viewport_.dpiScale)
        return;

    constexpr float shoulder = 0.2f;
    constexpr float feather = 0.75f; // Screen pixels, independent of DPI.
    constexpr int corners = 4;
    const float halfWidth = (std::min)(length * 0.13f, 7.0f * viewport_.dpiScale);
    const float headInset = std::hypot(length * shoulder, halfWidth) / halfWidth;
    const float tailInset = std::hypot(length * (1.0f - shoulder), halfWidth) / halfWidth;
    const float insetScale = headInset + tailInset;
    const float maxInset = length / insetScale;
    const float stroke = (std::max)(feather, thickness * viewport_.dpiScale);
    const float insets[] = {0.0f, feather, stroke, stroke + feather};

    // Nested contours give the narrow tip one continuous coverage ramp. The hole
    // closes where it becomes too narrow for the stroke and its antialiasing.
    const ImU32 transparent = color & ~IM_COL32_A_MASK;
    const auto shade = [&](float coverage) {
        const auto alpha = static_cast<ImU32>((color >> IM_COL32_A_SHIFT) * coverage + 0.5f);
        return transparent | (alpha << IM_COL32_A_SHIFT);
    };
    const ImU32 solid = shade((std::min)(1.0f, maxInset / feather));
    const ImU32 hole = shade(std::clamp((stroke + feather - maxInset) / feather, 0.0f, 1.0f));
    const ImU32 colors[] = {transparent, solid, solid, hole};
    const auto uv = ImGui::GetFontTexUvWhitePixel();
    const float axisX = dx / length, axisY = dy / length;
    const auto screen = [&](float along, float across) {
        return ImVec2(start.x + axisX * along - axisY * across, start.y + axisY * along + axisX * across);
    };

    constexpr int rings = 4;
    draw_.PrimReserve((rings - 1) * corners * 6, rings * corners);
    const auto base = draw_._VtxCurrentIdx;
    for (int ring = 0; ring < rings; ++ring)
    {
        const float inset = (std::min)(insets[ring], maxInset);
        const float front = inset * headInset;
        const float remaining = (std::max)(0.0f, length - inset * insetScale);
        const float wideAt = front + remaining * shoulder;
        const float width = halfWidth * remaining / length;
        const ImVec2 contour[] = {screen(front, 0), screen(wideAt, width),
            screen(front + remaining, 0), screen(wideAt, -width)};
        for (const auto& point : contour)
            draw_.PrimWriteVtx(point, uv, colors[ring]);
    }
    for (int ring = 0; ring < rings - 1; ++ring)
    {
        for (int corner = 0; corner < corners; ++corner)
        {
            const auto outer = static_cast<ImDrawIdx>(base + ring * corners + corner);
            const auto next = static_cast<ImDrawIdx>(base + ring * corners + (corner + 1) % corners);
            draw_.PrimWriteIdx(outer);
            draw_.PrimWriteIdx(next);
            draw_.PrimWriteIdx(next + corners);
            draw_.PrimWriteIdx(outer);
            draw_.PrimWriteIdx(next + corners);
            draw_.PrimWriteIdx(outer + corners);
        }
    }
}

void GizmoDraw::Joint(const Vector3f& origin, std::uint32_t color, float radius)
{
    const auto clip = ClipPoint(origin, viewProjection_);
    if (IsVisible(clip))
        draw_.AddCircleFilled(Project(clip, viewport_), radius * viewport_.dpiScale, color);
}

void GizmoDraw::LocalAxes(const Matrix4f& localToWorld, float size)
{
    const Vector3f origin(localToWorld.m + 12);
    const auto clip = ClipPoint(origin, viewProjection_);
    const float screenScale = 0.5f * viewport_.height *
        std::hypot(viewProjection_._12, viewProjection_._22, viewProjection_._32);
    if (!IsVisible(clip) || screenScale <= 0.0f)
        return;

    const float length = size * viewport_.dpiScale * clip.w / screenScale;
    for (std::size_t axis = 0; axis < 3; ++axis)
    {
        const Vector3f direction(localToWorld.m + axis * 4);
        const float magnitude = direction.Length();
        if (!std::isfinite(magnitude) || magnitude <= 0.0f)
            continue;
        const auto tip = ClipPoint(origin + direction * (length / magnitude), viewProjection_);
        ImVec2 start, end;
        if (ProjectSegment(clip, tip, viewport_, start, end))
            draw_.AddLine(start, end, AxisColors[axis], 2.0f * viewport_.dpiScale);
        if (IsVisible(tip))
        {
            end = Project(tip, viewport_);
            draw_.AddCircleFilled(end, 2.0f * viewport_.dpiScale, AxisColors[axis]);
            draw_.AddText({end.x + 3.0f * viewport_.dpiScale, end.y - 7.0f * viewport_.dpiScale},
                AxisColors[axis], AxisLabels[axis]);
        }
    }
}

void DrawLightDirectionGizmo(ImDrawList& draw, const GizmoViewport& area, const Matrix4f& view,
    const Vector3f& direction)
{
    const ImVec2 topLeft(area.x, area.y);
    const float width = area.width, height = area.height, dpiScale = area.dpiScale;
    const ImVec2 bottomRight(topLeft.x + width, topLeft.y + height);
    draw.AddRectFilled(topLeft, bottomRight, IM_COL32(14, 19, 25, 224), 5.0f * dpiScale);
    const bool showLabel = ImGui::CalcTextSize("Light").x + 24.0f * dpiScale < width * 0.74f;
    if (showLabel)
        draw.AddText(ImVec2(topLeft.x + 8.0f * dpiScale, topLeft.y + (height - ImGui::GetFontSize()) * 0.5f),
            IM_COL32(240, 218, 172, 255), "Light");

    constexpr auto color = IM_COL32(255, 200, 108, 255);
    const ImVec2 center(topLeft.x + width * (showLabel ? 0.74f : 0.5f), topLeft.y + height * 0.5f);
    const float lineWidth = 1.7f * dpiScale;
    const double length = std::hypot(double(direction.x), double(direction.y), double(direction.z));
    if (length == 0 || !std::isfinite(length))
    {
        draw.AddCircle(center, 6.0f * dpiScale, color, 0, lineWidth);
        return;
    }

    // Lighting stores the vector toward the light. The arrow shows the light rays.
    Vector3f cameraRay;
    Vector3Rotate(cameraRay, Vector3f(float(-direction.x / length), float(-direction.y / length),
        float(-direction.z / length)), view);
    const float screenLength = std::hypot(cameraRay.x, cameraRay.y);
    if (screenLength < 0.12f)
    {
        draw.AddCircle(center, 6.0f * dpiScale, color, 0, lineWidth);
        if (cameraRay.z > 0)
            draw.AddCircleFilled(center, 2.0f * dpiScale, color);
        else
        {
            const float d = 2.5f * dpiScale;
            draw.AddLine({center.x - d, center.y - d}, {center.x + d, center.y + d}, color, lineWidth);
            draw.AddLine({center.x + d, center.y - d}, {center.x - d, center.y + d}, color, lineWidth);
        }
        return;
    }

    const float x = cameraRay.x / screenLength;
    const float y = -cameraRay.y / screenLength;
    const float radius = 12.0f * dpiScale;
    const ImVec2 tip(center.x + x * radius, center.y + y * radius);
    const ImVec2 tail(center.x - x * radius, center.y - y * radius);
    const float headLength = 6.0f * dpiScale;
    const float headWidth = 4.0f * dpiScale;
    const ImVec2 base(tip.x - x * headLength, tip.y - y * headLength);
    draw.AddLine(tail, base, color, lineWidth);
    draw.AddTriangleFilled(tip, {base.x - y * headWidth, base.y + x * headWidth},
        {base.x + y * headWidth, base.y - x * headWidth}, color);
}

void DrawOrientationGizmo(ImDrawList& draw, const GizmoViewport& area, Matrix4f view)
{
    const ImVec2 topLeft(area.x, area.y);
    const float size = (std::min)(area.width, area.height), dpiScale = area.dpiScale;
    const ImVec2 center(topLeft.x + size * 0.5f, topLeft.y + size * 0.5f);
    view._41 = view._42 = 0.0f;
    view._43 = -3.0f;
    const auto projection = Matrix4f::PerspectiveFovRH(0.95f, 1.0f, 0.1f, 8.0f);
    const auto cube = Matrix4f::Scale(Vector3f(0.28f, 0.28f, 0.28f));
    const Vector3f axes[] = {{0.86f, 0.0f, 0.0f}, {0.0f, 0.86f, 0.0f}, {0.0f, 0.0f, 0.86f}};
    ImVec2 ends[3];
    draw.AddRectFilled(topLeft, ImVec2(topLeft.x + size, topLeft.y + size), IM_COL32(14, 19, 25, 224), 5.0f * dpiScale);
    for (std::size_t axis = 0; axis < 3; ++axis)
    {
        const auto tip = axes[axis] * view;
        const float scale = size * 0.5f * projection._11 / -tip.z;
        ends[axis] = ImVec2(center.x + tip.x * scale, center.y - tip.y * scale);
        draw.AddLine(center, ends[axis], AxisColors[axis], 2.0f * dpiScale);
    }
    ImGuizmo::SetDrawlist(&draw);
    ImGuizmo::SetRect(topLeft.x, topLeft.y, size, size);
    ImGuizmo::DrawCubes(view.Ptr(), projection.Ptr(), cube.Ptr(), 1);
    for (std::size_t axis = 0; axis < 3; ++axis)
    {
        draw.AddCircleFilled(ends[axis], 2.6f * dpiScale, AxisColors[axis]);
        draw.AddText(ImVec2(ends[axis].x + 4.0f * dpiScale, ends[axis].y - 8.0f * dpiScale), AxisColors[axis], AxisLabels[axis]);
    }
}

} // namespace Aurora
