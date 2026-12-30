#pragma once

#include "Render/RHI/Renderer.h"
#include "Scene/AABB.h"
#include <array>

namespace Aurora
{

class ShadowDepthProgram;

struct ShadowCasterDraw
{
    RenderOperator draw;
    Matrix4f world = Matrix4f::IDENTITY;
    Texture* opacity = nullptr;
    float cutoff = 0.0f;
    float opacityScale = 1.0f;
    // A mixed pass may select a cutout pipeline for just this submesh.
    ShadowDepthProgram* cutout = nullptr;
    // A missing bound (e.g. externally submitted skin) is conservatively visible.
    AABB worldBounds;
    unsigned shadowMask = 0xffff;
    bool opacityRed = false; // Raw UV, red coverage for hair cards.
};

struct ExtractedCamera;

struct ShadowCascade
{
    Matrix4f worldToClip = Matrix4f::IDENTITY;
    AABB casterBounds;
    float start = 0.0f, end = 0.0f, blendStart = 0.0f;
    float texelWorldSize = 0.0f, depthSpan = 0.0f;
    unsigned submitted = 0;
};

struct ShadowCascadeSet
{
    std::array<ShadowCascade, 4> levels{};
    unsigned count = 0, tileSize = 0;
    unsigned debugMode = 0;
    Vector4f viewDepth{0, 0, 0, 0};
    AABB casterBounds;
};

bool FitShadowCascades(const ExtractedCamera& camera, const Vector3f& directionToLight,
    float distance, unsigned count, unsigned tileSize, ShadowCascadeSet& out);
bool ShadowCascadeIntersects(const ShadowCascade& level, const AABB& bounds);

// The direction points from the surface toward the light, as in ViewParams.
bool FitDirectionalShadow(const AABB& sceneBounds, const Vector3f& directionToLight,
    unsigned mapSize, Matrix4f& worldToClip, bool snapToTexels = false,
    float* outTexelWorldSize = nullptr);

} // namespace Aurora
