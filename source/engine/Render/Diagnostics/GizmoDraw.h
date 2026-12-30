#pragma once

#include "Math/Matrix.h"

#include <cstdint>

struct ImDrawList;

namespace Aurora
{

struct GizmoViewport
{
    float x, y, width, height;
    float dpiScale = 1.0f;
};

// Draws into a caller-selected ImGui layer. Use a view-projection matrix with 0 <= z <= w.
class GizmoDraw
{
public:
    GizmoDraw(ImDrawList& draw, const GizmoViewport& viewport, const Matrix4f& viewProjection);
    ~GizmoDraw();
    GizmoDraw(const GizmoDraw&) = delete;
    GizmoDraw& operator=(const GizmoDraw&) = delete;

    void Bone(const Vector3f& from, const Vector3f& to, std::uint32_t color, float thickness = 1.0f);
    void Joint(const Vector3f& origin, std::uint32_t color, float radius = 2.0f);
    void LocalAxes(const Matrix4f& localToWorld, float size = 32.0f);

private:
    ImDrawList& draw_;
    GizmoViewport viewport_;
    Matrix4f viewProjection_;
};

void DrawOrientationGizmo(ImDrawList& draw, const GizmoViewport& area, Matrix4f view);
// The input points toward the light. The indicator shows the direction of its rays.
void DrawLightDirectionGizmo(ImDrawList& draw, const GizmoViewport& area, const Matrix4f& view,
    const Vector3f& direction);

} // namespace Aurora
