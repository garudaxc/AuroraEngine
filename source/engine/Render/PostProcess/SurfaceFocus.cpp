#include "Render/PostProcess/SurfaceFocus.h"
#include "Scene/SceneComponents.h"

namespace Aurora
{
void SurfaceFocus::AddTriangle(const Vector3f& a, const Vector3f& b, const Vector3f& c)
{
    const float area = (b - a).Cross(c - a).LengthSQ();
    if (!(area > 0) || !std::isfinite(area)) return;
    if (!nodes_.empty()) nodes_.clear();
    triangles_.push_back({a, b, c});
}

void SurfaceFocus::Build()
{
    nodes_.clear();
    if (!triangles_.empty()) Split(0, triangles_.size());
}

size_t SurfaceFocus::Split(size_t first, size_t count)
{
    const size_t index = nodes_.size();
    nodes_.push_back({});
    auto& node = nodes_.back();
    for (size_t i = first; i < first + count; ++i)
    {
        const auto& tri = triangles_[i];
        node.box.Merge(tri.a);
        node.box.Merge(tri.b);
        node.box.Merge(tri.c);
    }
    if (count <= 8)
    {
        node.first = first;
        node.count = count;
        return index;
    }

    const Vector3f extent = node.box.vMax - node.box.vMin;
    int axis = extent.x > extent.y ? 0 : 1;
    if (extent[axis] < extent.z) axis = 2;
    auto begin = triangles_.begin() + first;
    std::nth_element(begin, begin + count / 2, begin + count, [axis](const Triangle& a, const Triangle& b) {
        return a.a[axis] + a.b[axis] + a.c[axis] < b.a[axis] + b.b[axis] + b.c[axis];
    });
    // Children are depth-first. Recursion can reallocate nodes_.
    Split(first, count / 2);
    const auto right = Split(first + count / 2, count - count / 2);
    nodes_[index].right = right;
    return index;
}

void SurfaceFocus::Trace(size_t index, const Vector3f& origin, const Vector3f& dir, float nearPlane, float& depth) const
{
    const auto& node = nodes_[index];
    if (!node.box.IsIntersect(origin, dir)) return;
    if (node.right)
    {
        Trace(index + 1, origin, dir, nearPlane, depth);
        Trace(node.right, origin, dir, nearPlane, depth);
        return;
    }
    // Two-sided Moller-Trumbore. Use the closest hit inside the camera frustum.
    for (size_t i = node.first; i < node.first + node.count; ++i)
    {
        const auto& tri = triangles_[i];
        const Vector3f e1 = tri.b - tri.a, e2 = tri.c - tri.a;
        const Vector3f p = dir.Cross(e2);
        const float det = e1.Dot(p);
        if (std::abs(det) < 1e-12f) continue;
        const Vector3f t = origin - tri.a;
        const float u = t.Dot(p) / det;
        if (u < 0 || u > 1) continue;
        const Vector3f q = t.Cross(e1);
        const float v = dir.Dot(q) / det;
        if (v < 0 || u + v > 1) continue;
        const float hit = e2.Dot(q) / det;
        if (hit >= nearPlane && hit < depth) depth = hit;
    }
}

bool SurfaceFocus::Intersect(const Vector3f& origin, const Vector3f& dir, float nearPlane, float& depth) const
{
    const float farPlane = depth;
    if (!nodes_.empty()) Trace(0, origin, dir, nearPlane, depth);
    return depth < farPlane;
}

namespace
{
float Midpoint(const ImageSettings& image)
{
    return (image.nearBlurEnd + image.farBlurStart) * 0.5f;
}

bool Different(const Matrix4f& a, const Matrix4f& b)
{
    for (int i = 0; i < 16; ++i)
        if (std::abs(a.m[i] - b.m[i]) > 1e-6f) return true;
    return false;
}

bool SampleSubject(const SurfaceFocus& mesh, const CameraComponent& camera, const Matrix4f& world,
    const Matrix4f& view, float aspect, Vector3f& anchor, float& depth)
{
    const Matrix4f proj = camera.GetProjectionMatrix(aspect);
    const Matrix4f inverse = world.Inverse();
    const Vector3f eye = camera.GetEye();
    const Vector3f forward(-view._13, -view._23, -view._33);
    const Vector3f right(view._11, view._21, view._31), up(view._12, view._22, view._32);

    // Search outwards only when the centre misses, e.g. when panning past
    // the silhouette. Each ray advances by one unit of camera depth.
    float nearest = camera.farPlane_;
    const auto probe = [&](float x, float y) {
        const Vector3f offset = right * (x / proj._11) + up * (y / proj._22);
        const Vector3f start = camera.projection_ == CameraProjection::Orthographic ? eye + offset : eye;
        const Vector3f origin = start * inverse;
        const Vector3f dir = (eye + forward + offset) * inverse - origin;
        if (!mesh.Intersect(origin, dir, camera.nearPlane_, nearest)) return;
        anchor = origin + dir * nearest;
        depth = nearest;
    };
    probe(0, 0);
    if (nearest < camera.farPlane_) return true;
    // Among equally central probes prefer the foreground. Stopping on the
    // first ray can pick a rear layer through a gap at a silhouette.
    for (float r : {0.15f, 0.4f, 0.75f, 0.95f})
    {
        for (float x : {-r, 0.0f, r})
            for (float y : {-r, 0.0f, r})
                if (x != 0 || y != 0) probe(x, y);
        if (nearest < camera.farPlane_) return true;
    }
    return false;
}
} // namespace

void FocusTracker::SetDistance(ImageSettings& image, float meters)
{
    const float center = Midpoint(image);
    if (!(center > 0) || !std::isfinite(meters)) return;
    meters = (std::max)(0.001f, meters);
    if (meters == center) return;
    // Keep the artist's sharp band and both falloffs. When moving closer,
    // contract proportionally so that the near ramp cannot go behind the eye.
    const float scale = (std::min)(1.0f, meters / center);
    const auto move = [=](float& z) { z = (std::max)(0.0f, meters + (z - center) * scale); };
    move(image.nearBlurStart);
    move(image.nearBlurEnd);
    move(image.farBlurStart);
    move(image.farBlurEnd);
}

void FocusTracker::Reset(const CameraComponent& camera, const ImageSettings& authored)
{
    view_ = camera.GetViewMatrix();
    fov_ = camera.fovDeg_;
    world_ = Matrix4f::IDENTITY;
    tracking_ = anchored_ = initialized_ = false;
    distance_ = depth_ = Midpoint(authored);
}

void FocusTracker::Apply(const SurfaceFocus& mesh, const CameraComponent& camera, const Matrix4f& world,
    float aspect, ImageSettings& image, float dt, float offset, bool force)
{
    const auto view = camera.GetViewMatrix();
    // The first frame establishes the subject transform, including models
    // with a non-identity root. A cut must keep the authored focus unaltered.
    const bool changed = Different(view_, view) || camera.fovDeg_ != fov_ ||
        (initialized_ && (Different(world_, world) || aspect_ != aspect));
    if (force || changed || !initialized_)
    {
        view_ = view;
        world_ = world;
        aspect_ = aspect;
        fov_ = camera.fovDeg_;
        initialized_ = true;
        tracking_ = tracking_ || force || changed;
        if (tracking_)
        {
            target_ = camera.orbitDistance_;
            if (SampleSubject(mesh, camera, world, view, aspect, anchor_, target_))
                anchored_ = true;
            else if (anchored_)
            {
                // Keep the last subject point in focus through empty space.
                const float z = -(anchor_ * world * view).z;
                if (z >= camera.nearPlane_ && z < camera.farPlane_) target_ = z;
            }
        }
    }
    const float center = Midpoint(image);
    if (!tracking_) depth_ = center;
    else
    {
        const float target = std::clamp(target_, camera.nearPlane_, camera.farPlane_);
        const float blend = dt > 0 && depth_ > 0 ? 1.0f - std::exp(-24.0f * dt) : 1.0f;
        // Bound focus lag to the inner part of the sharp interval, even
        // during large wheel steps. Paused renders update immediately.
        const float tolerance = (std::max)(0.0f, image.farBlurStart - image.nearBlurEnd) *
            0.25f * (center > 0 ? (std::min)(1.0f, target / center) : 1.0f);
        depth_ = target + std::clamp((depth_ - target) * (1.0f - blend), -tolerance, tolerance);
    }
    distance_ = (std::max)(0.001f, depth_ + offset);
    SetDistance(image, distance_);
}
} // namespace Aurora
