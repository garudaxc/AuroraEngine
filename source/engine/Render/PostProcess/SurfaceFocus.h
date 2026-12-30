#pragma once

#include "Render/PostProcess/ImageSettings.h"
#include "Scene/AABB.h"
#include <vector>

namespace Aurora
{
class CameraComponent;

// CPU geometry for a rigid focus subject. Add eligible triangles in one local
// space and build once. Deliberately omit transparent shells and background.
class SurfaceFocus
{
public:
    void AddTriangle(const Vector3f& a, const Vector3f& b, const Vector3f& c);
    void Build();
    bool Ready() const { return !nodes_.empty(); }

    // Parameter along a local ray. Keeping the direction unnormalized after
    // transforming it preserves camera-axis depth even under nonuniform scale.
    bool Intersect(const Vector3f& origin, const Vector3f& direction, float nearPlane, float& depth) const;

private:
    struct Triangle { Vector3f a, b, c; };
    struct Node
    {
        AABB box;
        size_t first = 0, count = 0, right = 0;
    };
    std::vector<Triangle> triangles_;
    std::vector<Node> nodes_;

    size_t Split(size_t first, size_t count);
    void Trace(size_t node, const Vector3f& origin, const Vector3f& dir, float nearPlane, float& depth) const;
};

// Keep the authored depth bands on a camera cut. Recenter on the visible
// subject once the camera moves. Each Apply receives fresh authored settings.
class FocusTracker
{
public:
    void Reset(const CameraComponent& camera, const ImageSettings& authored = {});
    void Apply(const SurfaceFocus& mesh, const CameraComponent& camera, const Matrix4f& world,
        float aspect, ImageSettings& image, float dt, float offset = 0, bool force = false);
    static void SetDistance(ImageSettings& image, float meters);
    float Distance() const { return distance_; }
    bool Tracking() const { return tracking_; }

private:
    Matrix4f view_ = Matrix4f::IDENTITY, world_ = Matrix4f::IDENTITY;
    Vector3f anchor_ = Vector3f::ZERO;
    float fov_ = 0, depth_ = 0, distance_ = 0, aspect_ = 0, target_ = 0;
    bool tracking_ = false, anchored_ = false, initialized_ = false;
};
} // namespace Aurora
