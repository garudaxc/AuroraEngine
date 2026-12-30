#pragma once

#include "Render/Pipeline/SceneRenderExtractor.h"
#include "Math/MathFunction.h"
#include <algorithm>
#include <cmath>

namespace Aurora
{
// Per-draw inputs. The capture never binds the main view's screen-space buffers.
struct ReflectionView
{
    Texture* color = nullptr;
    Texture* depth = nullptr;
    Texture* coarse = nullptr;
    Matrix4f viewProjection = Matrix4f::IDENTITY;
    Matrix4f inverse = Matrix4f::IDENTITY;
    Vector4f params{0,0,0,0}; // mode (1 planar, 2 SSR), plane height, filter strength, focal length in pixels
    Vector4f trace{0,0,0,0};  // width, height, then SSR length/thickness or mobile coarse size
    bool planarActive = false;
    bool IsScreen() const { return params.x == 2.f; }
};

// Reflect across z = height. Rebuilding a right-handed camera reverses image X,
// preserving the normal rasterizer winding, including for two-sided materials.
inline bool MakeReflectionCamera(const ExtractedCamera& camera, float height, ExtractedCamera& mirror)
{
    if (camera.eye.z <= height + .001f || camera.proj._34 >= 0.f) return false;
    mirror = camera;
    mirror.eye.z = 2.f * height - camera.eye.z;
    mirror.forward.z *= -1.f;
    mirror.up = {camera.view._12, camera.view._22, -camera.view._32};
    mirror.right = {-camera.view._11, -camera.view._21, camera.view._31};
    mirror.view = Matrix4f::LookAtRH(mirror.eye, mirror.eye + mirror.forward, mirror.up);
    // Leave a guard band for rough footprints at the edges of the visible floor.
    mirror.proj._11 /= 1.08f;
    mirror.proj._22 /= 1.08f;
    // In a right-handed view clip.w is positive forward distance. Make clip.z
    // proportional to signed world height, with the most upward far corner at w.
    const float top = mirror.forward.z + std::abs(mirror.right.z / mirror.proj._11) +
        std::abs(mirror.up.z / mirror.proj._22) + (mirror.eye.z - height) / mirror.farPlane;
    if (top < .0001f) return false;
    mirror.proj._13 = mirror.right.z / top;
    mirror.proj._23 = mirror.up.z / top;
    mirror.proj._33 = -mirror.forward.z / top;
    mirror.proj._43 = (mirror.eye.z - height) / top;
    MatrixMultiply(mirror.viewProj, mirror.view, mirror.proj);
    return true;
}
} // namespace Aurora
