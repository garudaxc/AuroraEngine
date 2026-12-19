#pragma once

#include "Render/Renderer.h"
#include "Scene/AABB.h"

namespace Aurora
{

struct ShadowCasterDraw
{
    RenderOperator draw;
    Matrix4f world = Matrix4f::IDENTITY;
    Texture* opacity = nullptr;
    float cutoff = 0.0f;
};

// The direction points from the surface toward the light, as in ViewParams.
bool FitDirectionalShadow(const AABB& sceneBounds, const Vector3f& directionToLight,
    unsigned mapSize, Matrix4f& worldToClip, bool snapToTexels = false,
    float* outTexelWorldSize = nullptr);

} // namespace Aurora
