#pragma once

#include "Core/AgentTypes.h"
#include "Scene/AABB.h"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace Aurora
{

// A copy of the camera state used for the draw. Screen coordinates are framebuffer
// pixels with a top-left origin, including the viewport offset. Device depth is [0,1].
struct ProjectionView
{
    Matrix4f viewProj = Matrix4f::IDENTITY;
    float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;
    std::optional<Vector3f> eye;
};

struct ProjectionBounds
{
    std::uint64_t id;
    AABB bounds;
};

// Returns a clipped screen rectangle. A null in_frustum means there is no usable
// bounding volume or camera. A positive result says nothing about occlusion.
nlohmann::json ProjectScreenBounds(const ProjectionView& view, const AABB& bounds);

// Selection and subtree aggregation are done by the frame owner. No live scene
// data is accessed while projecting the selected bounds.
AgentResponse CameraProjectionQuery(std::string_view command, const ProjectionView& view,
    const nlohmann::json& params, AgentDetailLevel detail, const std::vector<ProjectionBounds>& bounds = {});

} // namespace Aurora
