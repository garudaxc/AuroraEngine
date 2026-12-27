#include "Render/MeshGen/Sdf2D.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace Aurora::MeshGen
{
namespace
{

inline float Length2(const Vector2f& v)
{
    return std::sqrt(v.x * v.x + v.y * v.y);
}

inline float Cross2(const Vector2f& a, const Vector2f& b)
{
    return a.x * b.y - a.y * b.x;
}

inline float Dot2(const Vector2f& a, const Vector2f& b)
{
    return a.x * b.x + a.y * b.y;
}

inline Vector2f Normalize2(const Vector2f& v, const Vector2f& fallback = {1.0f, 0.0f})
{
    const float len = Length2(v);
    return len > 1e-8f ? Vector2f(v.x / len, v.y / len) : fallback;
}

// ============================================================================
// 2D SDF Primitives
// ============================================================================

class Circle2DNode final : public Sdf2DNode
{
public:
    explicit Circle2DNode(float r) : r_((std::max)(1e-4f, r)) {}
    float Eval(const Vector2f& p) const override { return Length2(p) - r_; }
    AABB2D EstimateBounds() const override { return {{-r_, -r_}, {r_, r_}}; }

private:
    float r_;
};

class Box2DNode final : public Sdf2DNode
{
public:
    Box2DNode(const Vector2f& size, float round)
        : half_(Vector2f((std::max)(1e-4f, size.x) * 0.5f, (std::max)(1e-4f, size.y) * 0.5f)),
          round_(std::clamp(round, 0.0f, (std::min)(half_.x, half_.y) * 0.99f))
    {
    }
    float Eval(const Vector2f& p) const override
    {
        const float qx = std::fabs(p.x) - (half_.x - round_);
        const float qy = std::fabs(p.y) - (half_.y - round_);
        const float ox = (std::max)(qx, 0.0f);
        const float oy = (std::max)(qy, 0.0f);
        return std::sqrt(ox * ox + oy * oy) + (std::min)((std::max)(qx, qy), 0.0f) - round_;
    }
    AABB2D EstimateBounds() const override { return {{-half_.x, -half_.y}, {half_.x, half_.y}}; }

private:
    Vector2f half_;
    float round_;
};

class Ellipse2DNode final : public Sdf2DNode
{
public:
    explicit Ellipse2DNode(const Vector2f& radii)
        : r_((std::max)(1e-4f, radii.x), (std::max)(1e-4f, radii.y))
    {
    }
    float Eval(const Vector2f& p) const override
    {
        // Fast conservative ellipse SDF (Inigo Quilez scaled norm approximation with Lipschitz guard).
        const Vector2f q(p.x / r_.x, p.y / r_.y);
        const float k0 = Length2(q);
        if (k0 < 1e-6f)
            return -(std::min)(r_.x, r_.y);
        const float k1 = Length2(Vector2f(p.x / (r_.x * r_.x), p.y / (r_.y * r_.y)));
        return k0 * (k0 - 1.0f) / (std::max)(k1, 1e-6f);
    }
    AABB2D EstimateBounds() const override { return {{-r_.x, -r_.y}, {r_.x, r_.y}}; }
    float Lipschitz() const override { return (std::max)(r_.x, r_.y) / (std::min)(r_.x, r_.y); }

private:
    Vector2f r_;
};

class Ring2DNode final : public Sdf2DNode
{
public:
    Ring2DNode(float outerR, float innerR)
        : outer_((std::max)(1e-4f, outerR)),
          inner_(std::clamp(innerR, 0.0f, (std::max)(0.0f, outer_ - 1e-4f)))
    {
    }
    float Eval(const Vector2f& p) const override
    {
        const float d = Length2(p);
        return (std::max)(d - outer_, inner_ - d);
    }
    AABB2D EstimateBounds() const override { return {{-outer_, -outer_}, {outer_, outer_}}; }

private:
    float outer_;
    float inner_;
};

class RegularPolygon2DNode final : public Sdf2DNode
{
public:
    RegularPolygon2DNode(float radius, int sides)
        : r_((std::max)(1e-4f, radius)), n_(std::clamp(sides, 3, 64))
    {
        // Precompute apothem and vertices for exact edge distance & winding.
        const float step = kTwoPi / static_cast<float>(n_);
        verts_.reserve(static_cast<std::size_t>(n_));
        for (int i = 0; i < n_; ++i)
        {
            const float a = step * static_cast<float>(i);
            verts_.push_back(Vector2f(r_ * std::cos(a), r_ * std::sin(a)));
        }
    }
    float Eval(const Vector2f& p) const override;
    AABB2D EstimateBounds() const override { return {{-r_, -r_}, {r_, r_}}; }

private:
    float r_;
    int n_;
    std::vector<Vector2f> verts_;
};

class Star2DNode final : public Sdf2DNode
{
public:
    Star2DNode(float outerR, float innerR, int points)
        : outer_((std::max)(1e-4f, outerR))
    {
        const int n = std::clamp(points, 3, 64);
        const float inR = std::clamp(innerR, 1e-4f, outer_ * 0.99f);
        verts_.reserve(static_cast<std::size_t>(n * 2));
        for (int i = 0; i < n * 2; ++i)
        {
            const float a = (kPi * static_cast<float>(i)) / static_cast<float>(n);
            const float rr = (i % 2 == 0) ? outer_ : inR;
            verts_.push_back(Vector2f(rr * std::cos(a), rr * std::sin(a)));
        }
    }
    float Eval(const Vector2f& p) const override;
    AABB2D EstimateBounds() const override { return {{-outer_, -outer_}, {outer_, outer_}}; }

private:
    float outer_;
    std::vector<Vector2f> verts_;
};

float EvalPolygonSignedDistance(const std::vector<Vector2f>& verts, const Vector2f& p)
{
    const std::size_t n = verts.size();
    if (n < 3)
        return 1e6f;
    float dSq = Dot2(p - verts[0], p - verts[0]);
    float s = 1.0f;
    for (std::size_t i = 0, j = n - 1; i < n; j = i++)
    {
        const Vector2f e = verts[j] - verts[i];
        const Vector2f w = p - verts[i];
        const float ee = Dot2(e, e);
        const float t = ee > 1e-12f ? std::clamp(Dot2(w, e) / ee, 0.0f, 1.0f) : 0.0f;
        const Vector2f b = w - e * t;
        dSq = (std::min)(dSq, Dot2(b, b));

        const bool c0 = p.y >= verts[i].y;
        const bool c1 = p.y < verts[j].y;
        const bool c2 = e.x * w.y > e.y * w.x;
        if ((c0 && c1 && c2) || (!c0 && !c1 && !c2))
            s = -s;
    }
    return s * std::sqrt((std::max)(0.0f, dSq));
}

float RegularPolygon2DNode::Eval(const Vector2f& p) const
{
    return EvalPolygonSignedDistance(verts_, p);
}

float Star2DNode::Eval(const Vector2f& p) const
{
    return EvalPolygonSignedDistance(verts_, p);
}

class Polygon2DNode final : public Sdf2DNode
{
public:
    explicit Polygon2DNode(std::vector<Vector2f> pts) : verts_(std::move(pts))
    {
        for (const auto& v : verts_)
            bounds_.Merge(v);
        if (!bounds_.IsValid())
            bounds_ = {{-0.5f, -0.5f}, {0.5f, 0.5f}};
    }
    float Eval(const Vector2f& p) const override
    {
        return EvalPolygonSignedDistance(verts_, p);
    }
    AABB2D EstimateBounds() const override { return bounds_; }

private:
    std::vector<Vector2f> verts_;
    AABB2D bounds_;
};

class Capsule2DNode final : public Sdf2DNode
{
public:
    Capsule2DNode(const Vector2f& a, const Vector2f& b, float radius)
        : a_(a), b_(b), r_((std::max)(1e-4f, radius))
    {
        bounds_.Merge(a_);
        bounds_.Merge(b_);
        bounds_.Expand(r_);
    }
    float Eval(const Vector2f& p) const override
    {
        const Vector2f pa = p - a_;
        const Vector2f ba = b_ - a_;
        const float bb = Dot2(ba, ba);
        const float h = bb > 1e-12f ? std::clamp(Dot2(pa, ba) / bb, 0.0f, 1.0f) : 0.0f;
        return Length2(pa - ba * h) - r_;
    }
    AABB2D EstimateBounds() const override { return bounds_; }

private:
    Vector2f a_, b_;
    float r_;
    AABB2D bounds_;
};

class Arc2DNode final : public Sdf2DNode
{
public:
    Arc2DNode(float radius, float apertureDeg, float thickness, float offsetDeg)
        : ra_((std::max)(1e-4f, radius)),
          rb_((std::max)(1e-4f, thickness) * 0.5f),
          rot_(offsetDeg * kDegToRad)
    {
        const float halfAperture = std::clamp(apertureDeg, 1.0f, 360.0f) * 0.5f * kDegToRad;
        sc_ = Vector2f(std::sin(halfAperture), std::cos(halfAperture));
        c_ = std::cos(-rot_);
        s_ = std::sin(-rot_);
    }
    float Eval(const Vector2f& p) const override
    {
        // Rotate by -offset so arc center points along +Y.
        Vector2f q(c_ * p.x - s_ * p.y, s_ * p.x + c_ * p.y);
        q.x = std::fabs(q.x);
        if (sc_.y * q.x > sc_.x * q.y)
            return Length2(q - sc_ * ra_) - rb_;
        return std::fabs(Length2(q) - ra_) - rb_;
    }
    AABB2D EstimateBounds() const override
    {
        const float r = ra_ + rb_;
        return {{-r, -r}, {r, r}};
    }

private:
    float ra_, rb_, rot_, c_, s_;
    Vector2f sc_;
};

// ============================================================================
// 2D Boolean & Domain Modifiers
// ============================================================================

class Bool2DNode final : public Sdf2DNode
{
public:
    Bool2DNode(SdfBoolOp op, Sdf2DPtr a, Sdf2DPtr b, float k)
        : op_(op), a_(std::move(a)), b_(std::move(b)), k_((std::max)(0.0f, k))
    {
        bounds_ = a_->EstimateBounds();
        if (op_ == SdfBoolOp::Union || op_ == SdfBoolOp::SmoothUnion)
        {
            bounds_.Merge(b_->EstimateBounds());
            if (op_ == SdfBoolOp::SmoothUnion)
                bounds_.Expand(k_);
        }
        else if (op_ == SdfBoolOp::Intersect || op_ == SdfBoolOp::SmoothIntersect)
        {
            const AABB2D bb = b_->EstimateBounds();
            if (bounds_.IsValid() && bb.IsValid())
            {
                bounds_.vMin.x = (std::max)(bounds_.vMin.x, bb.vMin.x);
                bounds_.vMin.y = (std::max)(bounds_.vMin.y, bb.vMin.y);
                bounds_.vMax.x = (std::min)(bounds_.vMax.x, bb.vMax.x);
                bounds_.vMax.y = (std::min)(bounds_.vMax.y, bb.vMax.y);
                if (!bounds_.IsValid())
                    bounds_ = a_->EstimateBounds();
            }
        }
        else if (op_ == SdfBoolOp::SmoothSubtract)
        {
            bounds_.Expand(k_);
        }
    }
    float Eval(const Vector2f& p) const override
    {
        const float da = a_->Eval(p);
        const float db = b_->Eval(p);
        switch (op_)
        {
        case SdfBoolOp::Union: return (std::min)(da, db);
        case SdfBoolOp::Subtract: return (std::max)(da, -db);
        case SdfBoolOp::Intersect: return (std::max)(da, db);
        case SdfBoolOp::SmoothUnion: return SmoothMin(da, db, k_);
        case SdfBoolOp::SmoothSubtract: return SmoothMax(da, -db, k_);
        case SdfBoolOp::SmoothIntersect: return SmoothMax(da, db, k_);
        }
        return da;
    }
    AABB2D EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return (std::max)(a_->Lipschitz(), b_->Lipschitz()); }

private:
    SdfBoolOp op_;
    Sdf2DPtr a_, b_;
    float k_;
    AABB2D bounds_;
};

class Transform2DNode final : public Sdf2DNode
{
public:
    Transform2DNode(Sdf2DPtr src, const Vector2f& t, float rotDeg, const Vector2f& s)
        : src_(std::move(src)),
          t_(t),
          c_(std::cos(-rotDeg * kDegToRad)),
          s_(std::sin(-rotDeg * kDegToRad)),
          scale_((std::max)(1e-4f, s.x), (std::max)(1e-4f, s.y))
    {
        minScale_ = (std::min)(scale_.x, scale_.y);
        maxScale_ = (std::max)(scale_.x, scale_.y);
        const AABB2D sb = src_->EstimateBounds();
        const float rc = std::cos(rotDeg * kDegToRad);
        const float rs = std::sin(rotDeg * kDegToRad);
        const Vector2f corners[4] = {
            {sb.vMin.x * scale_.x, sb.vMin.y * scale_.y},
            {sb.vMax.x * scale_.x, sb.vMin.y * scale_.y},
            {sb.vMax.x * scale_.x, sb.vMax.y * scale_.y},
            {sb.vMin.x * scale_.x, sb.vMax.y * scale_.y},
        };
        for (const auto& pt : corners)
            bounds_.Merge(Vector2f(rc * pt.x - rs * pt.y + t_.x, rs * pt.x + rc * pt.y + t_.y));
    }
    float Eval(const Vector2f& p) const override
    {
        const Vector2f d = p - t_;
        const Vector2f r(c_ * d.x - s_ * d.y, s_ * d.x + c_ * d.y);
        return src_->Eval(Vector2f(r.x / scale_.x, r.y / scale_.y)) * minScale_;
    }
    AABB2D EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz() * (maxScale_ / minScale_); }

private:
    Sdf2DPtr src_;
    Vector2f t_, scale_;
    float c_, s_, minScale_, maxScale_;
    AABB2D bounds_;
};

class Mirror2DNode final : public Sdf2DNode
{
public:
    Mirror2DNode(Sdf2DPtr src, int axis, float offset)
        : src_(std::move(src)), axis_(axis == 1 ? 1 : 0), offset_(offset)
    {
        const AABB2D sb = src_->EstimateBounds();
        bounds_ = sb;
        Vector2f lo = sb.vMin;
        Vector2f hi = sb.vMax;
        if (axis_ == 0)
        {
            lo.x = 2.0f * offset_ - sb.vMax.x;
            hi.x = 2.0f * offset_ - sb.vMin.x;
        }
        else
        {
            lo.y = 2.0f * offset_ - sb.vMax.y;
            hi.y = 2.0f * offset_ - sb.vMin.y;
        }
        bounds_.Merge(lo);
        bounds_.Merge(hi);
    }
    float Eval(const Vector2f& p) const override
    {
        Vector2f q = p;
        if (axis_ == 0)
            q.x = offset_ + std::fabs(p.x - offset_);
        else
            q.y = offset_ + std::fabs(p.y - offset_);
        return src_->Eval(q);
    }
    AABB2D EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf2DPtr src_;
    int axis_;
    float offset_;
    AABB2D bounds_;
};

class Repeat2DNode final : public Sdf2DNode
{
public:
    Repeat2DNode(Sdf2DPtr src, const Vector2f& spacing, const Vector2f& cMin, const Vector2f& cMax)
        : src_(std::move(src)),
          spacing_((std::max)(1e-4f, spacing.x), (std::max)(1e-4f, spacing.y)),
          cMin_((std::min)(cMin.x, cMax.x), (std::min)(cMin.y, cMax.y)),
          cMax_((std::max)(cMin.x, cMax.x), (std::max)(cMin.y, cMax.y))
    {
        const AABB2D sb = src_->EstimateBounds();
        bounds_.Merge(Vector2f(sb.vMin.x + cMin_.x * spacing_.x, sb.vMin.y + cMin_.y * spacing_.y));
        bounds_.Merge(Vector2f(sb.vMax.x + cMax_.x * spacing_.x, sb.vMax.y + cMax_.y * spacing_.y));
    }
    float Eval(const Vector2f& p) const override
    {
        const float ix = std::clamp(std::round(p.x / spacing_.x), cMin_.x, cMax_.x);
        const float iy = std::clamp(std::round(p.y / spacing_.y), cMin_.y, cMax_.y);
        return src_->Eval(Vector2f(p.x - spacing_.x * ix, p.y - spacing_.y * iy));
    }
    AABB2D EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf2DPtr src_;
    Vector2f spacing_, cMin_, cMax_;
    AABB2D bounds_;
};

class PolarRepeat2DNode final : public Sdf2DNode
{
public:
    PolarRepeat2DNode(Sdf2DPtr src, int count, float offsetDeg)
        : src_(std::move(src)), count_(std::clamp(count, 2, 128)), offsetRad_(offsetDeg * kDegToRad)
    {
        const AABB2D sb = src_->EstimateBounds();
        float rMax = 0.0f;
        const Vector2f pts[4] = {sb.vMin, {sb.vMax.x, sb.vMin.y}, sb.vMax, {sb.vMin.x, sb.vMax.y}};
        for (const auto& pt : pts)
            rMax = (std::max)(rMax, Length2(pt));
        bounds_ = {{-rMax, -rMax}, {rMax, rMax}};
    }
    float Eval(const Vector2f& p) const override
    {
        const float sector = kTwoPi / static_cast<float>(count_);
        const float r = Length2(p);
        float a = std::atan2(p.y, p.x) - offsetRad_;
        a = std::fmod(a + sector * 0.5f, sector);
        if (a < 0.0f)
            a += sector;
        a -= sector * 0.5f;
        return src_->Eval(Vector2f(r * std::cos(a), r * std::sin(a)));
    }
    AABB2D EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf2DPtr src_;
    int count_;
    float offsetRad_;
    AABB2D bounds_;
};

class Round2DNode final : public Sdf2DNode
{
public:
    Round2DNode(Sdf2DPtr src, float r) : src_(std::move(src)), r_((std::max)(0.0f, r))
    {
        bounds_ = src_->EstimateBounds();
        bounds_.Expand(r_);
    }
    float Eval(const Vector2f& p) const override { return src_->Eval(p) - r_; }
    AABB2D EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf2DPtr src_;
    float r_;
    AABB2D bounds_;
};

class Onion2DNode final : public Sdf2DNode
{
public:
    Onion2DNode(Sdf2DPtr src, float t) : src_(std::move(src)), half_((std::max)(1e-4f, t) * 0.5f)
    {
        bounds_ = src_->EstimateBounds();
        bounds_.Expand(half_);
    }
    float Eval(const Vector2f& p) const override { return std::fabs(src_->Eval(p)) - half_; }
    AABB2D EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf2DPtr src_;
    float half_;
    AABB2D bounds_;
};

// ============================================================================
// Contour Processing & Earcut Triangulation
// ============================================================================

float SignedPolygonArea(const std::vector<Vector2f>& pts)
{
    double sum = 0.0;
    const std::size_t n = pts.size();
    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& a = pts[i];
        const auto& b = pts[(i + 1) % n];
        sum += static_cast<double>(a.x) * b.y - static_cast<double>(b.x) * a.y;
    }
    return static_cast<float>(0.5 * sum);
}

bool PointInPolygon(const std::vector<Vector2f>& poly, const Vector2f& p)
{
    bool inside = false;
    const std::size_t n = poly.size();
    for (std::size_t i = 0, j = n - 1; i < n; j = i++)
    {
        const auto& a = poly[i];
        const auto& b = poly[j];
        if (((a.y > p.y) != (b.y > p.y)) &&
            (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y + 1e-30f) + a.x))
        {
            inside = !inside;
        }
    }
    return inside;
}

bool PointInTriangle2D(const Vector2f& p, const Vector2f& a, const Vector2f& b, const Vector2f& c)
{
    const float c1 = Cross2(b - a, p - a);
    const float c2 = Cross2(c - b, p - b);
    const float c3 = Cross2(a - c, p - c);
    return (c1 >= -1e-7f) && (c2 >= -1e-7f) && (c3 >= -1e-7f);
}

bool SegmentsIntersectStrict(const Vector2f& a, const Vector2f& b, const Vector2f& c, const Vector2f& d)
{
    const float o1 = Cross2(b - a, c - a);
    const float o2 = Cross2(b - a, d - a);
    const float o3 = Cross2(d - c, a - c);
    const float o4 = Cross2(d - c, b - c);
    return ((o1 > 1e-7f && o2 < -1e-7f) || (o1 < -1e-7f && o2 > 1e-7f)) &&
        ((o3 > 1e-7f && o4 < -1e-7f) || (o3 < -1e-7f && o4 > 1e-7f));
}

// Bridges one CW hole loop into a CCW outer loop using the rightmost hole vertex.
void MergeHoleIntoOuter(std::vector<Vector2f>& outer, const std::vector<Vector2f>& hole)
{
    if (hole.size() < 3 || outer.size() < 3)
        return;

    std::size_t maxIdx = 0;
    for (std::size_t i = 1; i < hole.size(); ++i)
        if (hole[i].x > hole[maxIdx].x || (hole[i].x == hole[maxIdx].x && hole[i].y > hole[maxIdx].y))
            maxIdx = i;
    const Vector2f M = hole[maxIdx];

    // Cast +X ray from M to find closest intersection with outer boundary.
    float bestX = std::numeric_limits<float>::infinity();
    std::size_t bestEdge = 0;
    Vector2f bestPt = outer[0];
    bool found = false;
    for (std::size_t i = 0; i < outer.size(); ++i)
    {
        const Vector2f a = outer[i];
        const Vector2f b = outer[(i + 1) % outer.size()];
        if ((a.y <= M.y && b.y >= M.y) || (b.y <= M.y && a.y >= M.y))
        {
            const float dy = b.y - a.y;
            if (std::fabs(dy) < 1e-8f)
                continue;
            const float t = (M.y - a.y) / dy;
            if (t < 0.0f || t > 1.0f)
                continue;
            const float ix = a.x + t * (b.x - a.x);
            if (ix >= M.x - 1e-6f && ix < bestX)
            {
                bestX = ix;
                bestEdge = i;
                bestPt = Vector2f(ix, M.y);
                found = true;
            }
        }
    }

    std::size_t bridgeOuter = 0;
    if (!found)
    {
        // Fallback to nearest outer vertex.
        float bestDistSq = std::numeric_limits<float>::infinity();
        for (std::size_t i = 0; i < outer.size(); ++i)
        {
            const float dSq = Dot2(outer[i] - M, outer[i] - M);
            if (dSq < bestDistSq)
            {
                bestDistSq = dSq;
                bridgeOuter = i;
            }
        }
    }
    else
    {
        const std::size_t e0 = bestEdge;
        const std::size_t e1 = (bestEdge + 1) % outer.size();
        const std::size_t candidate = outer[e0].x >= outer[e1].x ? e0 : e1;
        bridgeOuter = candidate;
        const Vector2f P = outer[candidate];
        // Check if any reflex outer vertex lies inside triangle (M, bestPt, P).
        float minAngle = std::numeric_limits<float>::infinity();
        bool chosen = false;
        for (std::size_t i = 0; i < outer.size(); ++i)
        {
            if (i == e0 || i == e1)
                continue;
            const Vector2f R = outer[i];
            if (R.x < M.x - 1e-6f)
                continue;
            const Vector2f prev = outer[(i + outer.size() - 1) % outer.size()];
            const Vector2f next = outer[(i + 1) % outer.size()];
            const bool isReflex = Cross2(R - prev, next - R) < 0.0f;
            if (!isReflex)
                continue;
            if (PointInTriangle2D(R, M, bestPt, P) || PointInTriangle2D(R, M, P, bestPt))
            {
                const Vector2f diff = R - M;
                const float angle = std::fabs(std::atan2(diff.y, diff.x));
                if (angle < minAngle)
                {
                    minAngle = angle;
                    bridgeOuter = i;
                    chosen = true;
                }
            }
        }
        (void)chosen;
    }

    // Splice hole loop into outer at bridgeOuter <-> maxIdx.
    std::vector<Vector2f> merged;
    merged.reserve(outer.size() + hole.size() + 2);
    for (std::size_t i = 0; i <= bridgeOuter; ++i)
        merged.push_back(outer[i]);
    for (std::size_t k = 0; k <= hole.size(); ++k)
        merged.push_back(hole[(maxIdx + k) % hole.size()]);
    merged.push_back(outer[bridgeOuter]);
    for (std::size_t i = bridgeOuter + 1; i < outer.size(); ++i)
        merged.push_back(outer[i]);
    outer = std::move(merged);
}

// Triangulates a single CCW polygon with optional CW holes using ear clipping.
bool TriangulatePolygonWithHoles(std::vector<Vector2f> outer,
    std::vector<std::vector<Vector2f>> holes,
    std::vector<Vector2f>& outVerts,
    std::vector<std::array<std::uint32_t, 3>>& outTris)
{
    outVerts.clear();
    outTris.clear();
    if (outer.size() < 3)
        return false;
    if (SignedPolygonArea(outer) < 0.0f)
        std::reverse(outer.begin(), outer.end());

    // Sort holes by descending max-X so inner bridge segments never cross unmerged holes.
    std::sort(holes.begin(), holes.end(), [](const std::vector<Vector2f>& a, const std::vector<Vector2f>& b) {
        auto maxX = [](const std::vector<Vector2f>& poly) {
            float m = -1e30f;
            for (const auto& p : poly) m = (std::max)(m, p.x);
            return m;
        };
        return maxX(a) > maxX(b);
    });
    for (auto& h : holes)
    {
        if (SignedPolygonArea(h) > 0.0f)
            std::reverse(h.begin(), h.end());
        MergeHoleIntoOuter(outer, h);
    }

    outVerts = outer;
    std::vector<std::uint32_t> ring;
    ring.reserve(outVerts.size());
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(outVerts.size()); ++i)
        ring.push_back(i);

    std::size_t guard = ring.size() * ring.size() + 16;
    while (ring.size() > 3 && guard-- > 0)
    {
        bool clipped = false;
        const std::size_t m = ring.size();
        for (std::size_t i = 0; i < m; ++i)
        {
            const std::uint32_t iPrev = ring[(i + m - 1) % m];
            const std::uint32_t iCurr = ring[i];
            const std::uint32_t iNext = ring[(i + 1) % m];
            const Vector2f& a = outVerts[iPrev];
            const Vector2f& b = outVerts[iCurr];
            const Vector2f& c = outVerts[iNext];
            if (Cross2(b - a, c - b) <= 1e-8f)
                continue;
            bool blocked = false;
            for (std::size_t k = 0; k < m; ++k)
            {
                const std::uint32_t idx = ring[k];
                if (idx == iPrev || idx == iCurr || idx == iNext)
                    continue;
                const Vector2f& p = outVerts[idx];
                // Skip exact duplicate bridge vertices.
                if (Dot2(p - a, p - a) < 1e-12f || Dot2(p - b, p - b) < 1e-12f || Dot2(p - c, p - c) < 1e-12f)
                    continue;
                if (PointInTriangle2D(p, a, b, c))
                {
                    blocked = true;
                    break;
                }
            }
            if (blocked)
                continue;
            outTris.push_back({iPrev, iCurr, iNext});
            ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(i));
            clipped = true;
            break;
        }
        if (!clipped)
        {
            // Fallback: drop near-collinear/duplicate vertices to avoid deadlock on bridged holes.
            bool dropped = false;
            for (std::size_t i = 0; i < ring.size(); ++i)
            {
                const Vector2f& a = outVerts[ring[(i + ring.size() - 1) % ring.size()]];
                const Vector2f& b = outVerts[ring[i]];
                const Vector2f& c = outVerts[ring[(i + 1) % ring.size()]];
                if (std::fabs(Cross2(b - a, c - b)) < 1e-6f)
                {
                    ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(i));
                    dropped = true;
                    break;
                }
            }
            if (!dropped)
                break;
        }
    }
    if (ring.size() == 3)
        outTris.push_back({ring[0], ring[1], ring[2]});
    return !outTris.empty();
}

void SimplifyContour(std::vector<Vector2f>& pts, float angleThresholdDeg)
{
    if (pts.size() <= 4)
        return;
    const float cosThresh = std::cos(std::clamp(angleThresholdDeg, 0.5f, 45.0f) * kDegToRad);
    std::vector<Vector2f> out;
    out.reserve(pts.size());
    const std::size_t n = pts.size();
    for (std::size_t i = 0; i < n; ++i)
    {
        const Vector2f& prev = pts[(i + n - 1) % n];
        const Vector2f& curr = pts[i];
        const Vector2f& next = pts[(i + 1) % n];
        const Vector2f d0 = curr - prev;
        const Vector2f d1 = next - curr;
        const float l0 = Length2(d0);
        const float l1 = Length2(d1);
        if (l0 < 1e-6f || l1 < 1e-6f)
            continue;
        const float dot = Dot2(d0 / l0, d1 / l1);
        if (dot > cosThresh && !out.empty())
            continue;
        out.push_back(curr);
    }
    if (out.size() >= 3)
        pts = std::move(out);
}

struct PolygonGroup
{
    std::vector<Vector2f> outer;
    std::vector<std::vector<Vector2f>> holes;
};

std::vector<PolygonGroup> BuildPolygonGroups(const std::vector<ContourLoop>& loops)
{
    std::vector<const ContourLoop*> outers;
    std::vector<const ContourLoop*> holes;
    for (const auto& loop : loops)
    {
        if (loop.points.size() < 3)
            continue;
        if (loop.signedArea >= 0.0f)
            outers.push_back(&loop);
        else
            holes.push_back(&loop);
    }
    std::vector<PolygonGroup> groups;
    groups.reserve(outers.size());
    for (const auto* o : outers)
    {
        PolygonGroup g;
        g.outer = o->points;
        groups.push_back(std::move(g));
    }
    for (const auto* h : holes)
    {
        // Pick smallest-area enclosing outer loop.
        std::size_t bestIdx = groups.size();
        float bestArea = std::numeric_limits<float>::infinity();
        for (std::size_t i = 0; i < outers.size(); ++i)
        {
            if (outers[i]->signedArea < bestArea && PointInPolygon(outers[i]->points, h->points[0]))
            {
                bestArea = outers[i]->signedArea;
                bestIdx = i;
            }
        }
        if (bestIdx < groups.size())
            groups[bestIdx].holes.push_back(h->points);
    }
    return groups;
}

std::vector<Vector2f> ComputeLoopNormalsOutward(const std::vector<Vector2f>& pts, bool isOuter)
{
    const std::size_t n = pts.size();
    std::vector<Vector2f> out(n, Vector2f(1.0f, 0.0f));
    const float sign = isOuter ? 1.0f : -1.0f;
    for (std::size_t i = 0; i < n; ++i)
    {
        const Vector2f& prev = pts[(i + n - 1) % n];
        const Vector2f& curr = pts[i];
        const Vector2f& next = pts[(i + 1) % n];
        const Vector2f e0 = Normalize2(curr - prev);
        const Vector2f e1 = Normalize2(next - curr);
        // For CCW outer loop, outward normal of edge (dx, dy) is (dy, -dx).
        const Vector2f n0(e0.y * sign, -e0.x * sign);
        const Vector2f n1(e1.y * sign, -e1.x * sign);
        out[i] = Normalize2(n0 + n1, n0);
    }
    return out;
}

} // namespace

bool TriangulateSimpleLoop(const std::vector<Vector2f>& loop, std::vector<std::array<std::uint32_t, 3>>& triangles)
{
    std::vector<Vector2f> vertices;
    return SignedPolygonArea(loop) > 0 && TriangulatePolygonWithHoles(loop, {}, vertices, triangles) &&
           triangles.size() + 2 == loop.size();
}

Sdf2DPtr MakeCircle2D(float radius) { return std::make_shared<Circle2DNode>(radius); }
Sdf2DPtr MakeBox2D(const Vector2f& size, float round) { return std::make_shared<Box2DNode>(size, round); }
Sdf2DPtr MakeEllipse2D(const Vector2f& radii) { return std::make_shared<Ellipse2DNode>(radii); }
Sdf2DPtr MakeRing2D(float outerRadius, float innerRadius) { return std::make_shared<Ring2DNode>(outerRadius, innerRadius); }
Sdf2DPtr MakeRegularPolygon2D(float radius, int sides) { return std::make_shared<RegularPolygon2DNode>(radius, sides); }
Sdf2DPtr MakeStar2D(float outerRadius, float innerRadius, int points) { return std::make_shared<Star2DNode>(outerRadius, innerRadius, points); }
Sdf2DPtr MakeCapsule2D(const Vector2f& a, const Vector2f& b, float radius) { return std::make_shared<Capsule2DNode>(a, b, radius); }
Sdf2DPtr MakeArc2D(float radius, float apertureDeg, float thickness, float angleOffsetDeg) { return std::make_shared<Arc2DNode>(radius, apertureDeg, thickness, angleOffsetDeg); }
Sdf2DPtr MakePolygon2D(std::vector<Vector2f> points) { return std::make_shared<Polygon2DNode>(std::move(points)); }
Sdf2DPtr MakeBool2D(SdfBoolOp op, Sdf2DPtr a, Sdf2DPtr b, float k) { return std::make_shared<Bool2DNode>(op, std::move(a), std::move(b), k); }
Sdf2DPtr MakeTransform2D(Sdf2DPtr source, const Vector2f& translate, float rotateDeg, const Vector2f& scale) { return std::make_shared<Transform2DNode>(std::move(source), translate, rotateDeg, scale); }
Sdf2DPtr MakeMirror2D(Sdf2DPtr source, int axis, float offset) { return std::make_shared<Mirror2DNode>(std::move(source), axis, offset); }
Sdf2DPtr MakeRepeat2D(Sdf2DPtr source, const Vector2f& spacing, const Vector2f& countMin, const Vector2f& countMax) { return std::make_shared<Repeat2DNode>(std::move(source), spacing, countMin, countMax); }
Sdf2DPtr MakePolarRepeat2D(Sdf2DPtr source, int count, float offsetDeg) { return std::make_shared<PolarRepeat2DNode>(std::move(source), count, offsetDeg); }
Sdf2DPtr MakeRound2D(Sdf2DPtr source, float radius) { return std::make_shared<Round2DNode>(std::move(source), radius); }
Sdf2DPtr MakeOnion2D(Sdf2DPtr source, float thickness) { return std::make_shared<Onion2DNode>(std::move(source), thickness); }

bool ExtractSdf2DContours(const Sdf2DNode& sdf,
    const AABB2D& bounds,
    std::uint32_t resolution,
    float simplifyAngleDeg,
    std::vector<ContourLoop>& outLoops,
    std::string& error)
{
    outLoops.clear();
    if (!bounds.IsValid())
    {
        error = "ExtractSdf2DContours: invalid bounds.";
        return false;
    }
    const std::uint32_t res = std::clamp(resolution, 12u, 256u);
    const Vector2f size = bounds.Size();
    const float maxSide = (std::max)(size.x, size.y);
    if (maxSide < 1e-5f)
    {
        error = "ExtractSdf2DContours: degenerate bounds.";
        return false;
    }
    const float step = maxSide / static_cast<float>(res);
    const std::uint32_t nx = (std::max)(2u, static_cast<std::uint32_t>(std::ceil(size.x / step))) + 2u;
    const std::uint32_t ny = (std::max)(2u, static_cast<std::uint32_t>(std::ceil(size.y / step))) + 2u;
    const Vector2f origin = bounds.vMin - Vector2f(step, step);

    std::vector<float> field(static_cast<std::size_t>(nx + 1) * (ny + 1), 1.0f);
    auto idx = [&](std::uint32_t x, std::uint32_t y) { return static_cast<std::size_t>(y) * (nx + 1) + x; };
    for (std::uint32_t y = 0; y <= ny; ++y)
    {
        for (std::uint32_t x = 0; x <= nx; ++x)
        {
            const Vector2f p(origin.x + static_cast<float>(x) * step, origin.y + static_cast<float>(y) * step);
            field[idx(x, y)] = sdf.Eval(p);
        }
    }

    auto refineZero = [&](const Vector2f& a, float fa, const Vector2f& b, float fb) -> Vector2f {
        Vector2f lo = a, hi = b;
        float flo = fa;
        float denom = fa - fb;
        float t = std::fabs(denom) > 1e-12f ? std::clamp(fa / denom, 0.0f, 1.0f) : 0.5f;
        Vector2f mid = lo + (hi - lo) * t;
        for (int it = 0; it < 5; ++it)
        {
            const float fm = sdf.Eval(mid);
            if ((fm < 0.0f) == (flo < 0.0f))
            {
                lo = mid;
                flo = fm;
            }
            else
            {
                hi = mid;
            }
            mid = (lo + hi) * 0.5f;
        }
        return mid;
    };

    // Edge keys identify shared grid edges so Marching Squares segments chain cleanly.
    auto horizKey = [&](std::uint32_t x, std::uint32_t y) -> std::uint64_t {
        return (static_cast<std::uint64_t>(y) << 32) | (static_cast<std::uint64_t>(x) << 1);
    };
    auto vertKey = [&](std::uint32_t x, std::uint32_t y) -> std::uint64_t {
        return (static_cast<std::uint64_t>(y) << 32) | (static_cast<std::uint64_t>(x) << 1) | 1ull;
    };

    std::unordered_map<std::uint64_t, Vector2f> edgePoints;
    auto getEdgePt = [&](std::uint64_t key, std::uint32_t ax, std::uint32_t ay, std::uint32_t bx, std::uint32_t by) -> Vector2f {
        if (const auto it = edgePoints.find(key); it != edgePoints.end())
            return it->second;
        const Vector2f pa(origin.x + static_cast<float>(ax) * step, origin.y + static_cast<float>(ay) * step);
        const Vector2f pb(origin.x + static_cast<float>(bx) * step, origin.y + static_cast<float>(by) * step);
        const Vector2f pt = refineZero(pa, field[idx(ax, ay)], pb, field[idx(bx, by)]);
        edgePoints.emplace(key, pt);
        return pt;
    };

    // Directed edges keeping interior (d < 0) on the LEFT -> CCW outer loops, CW holes.
    std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> adj;
    auto emitSeg = [&](std::uint64_t from, std::uint64_t to) {
        adj[from].push_back(to);
    };

    for (std::uint32_t y = 0; y < ny; ++y)
    {
        for (std::uint32_t x = 0; x < nx; ++x)
        {
            const float f0 = field[idx(x, y)];         // BL
            const float f1 = field[idx(x + 1, y)];     // BR
            const float f2 = field[idx(x + 1, y + 1)]; // TR
            const float f3 = field[idx(x, y + 1)];     // TL
            const int mask = (f0 < 0.0f ? 1 : 0) | (f1 < 0.0f ? 2 : 0) |
                (f2 < 0.0f ? 4 : 0) | (f3 < 0.0f ? 8 : 0);
            if (mask == 0 || mask == 15)
                continue;

            const std::uint64_t eB = horizKey(x, y);
            const std::uint64_t eR = vertKey(x + 1, y);
            const std::uint64_t eT = horizKey(x, y + 1);
            const std::uint64_t eL = vertKey(x, y);
            if (mask != 0 && mask != 15)
            {
                if ((f0 < 0.0f) != (f1 < 0.0f)) (void)getEdgePt(eB, x, y, x + 1, y);
                if ((f1 < 0.0f) != (f2 < 0.0f)) (void)getEdgePt(eR, x + 1, y, x + 1, y + 1);
                if ((f3 < 0.0f) != (f2 < 0.0f)) (void)getEdgePt(eT, x, y + 1, x + 1, y + 1);
                if ((f0 < 0.0f) != (f3 < 0.0f)) (void)getEdgePt(eL, x, y, x, y + 1);
            }

            // Saddle disambiguation using cell center sample.
            const float center = (mask == 5 || mask == 10)
                ? sdf.Eval(Vector2f(origin.x + (static_cast<float>(x) + 0.5f) * step,
                                    origin.y + (static_cast<float>(y) + 0.5f) * step))
                : 0.0f;

            // Directed segment (from -> to) with negative (interior) on left.
            switch (mask)
            {
            case 1:  emitSeg(eB, eL); break;
            case 2:  emitSeg(eR, eB); break;
            case 3:  emitSeg(eR, eL); break;
            case 4:  emitSeg(eT, eR); break;
            case 5:
                if (center < 0.0f) { emitSeg(eT, eL); emitSeg(eB, eR); }
                else               { emitSeg(eB, eL); emitSeg(eT, eR); }
                break;
            case 6:  emitSeg(eT, eB); break;
            case 7:  emitSeg(eT, eL); break;
            case 8:  emitSeg(eL, eT); break;
            case 9:  emitSeg(eB, eT); break;
            case 10:
                if (center < 0.0f) { emitSeg(eR, eT); emitSeg(eL, eB); }
                else               { emitSeg(eL, eT); emitSeg(eR, eB); }
                break;
            case 11: emitSeg(eR, eT); break;
            case 12: emitSeg(eL, eR); break;
            case 13: emitSeg(eB, eR); break;
            case 14: emitSeg(eL, eB); break;
            default: break;
            }
        }
    }

    // Chain directed segments into closed loops.
    while (!adj.empty())
    {
        auto itStart = adj.begin();
        const std::uint64_t startKey = itStart->first;
        std::vector<std::uint64_t> chain;
        chain.push_back(startKey);
        std::uint64_t cur = startKey;
        std::size_t guard = edgePoints.size() + 4;
        while (guard-- > 0)
        {
            auto it = adj.find(cur);
            if (it == adj.end() || it->second.empty())
                break;
            const std::uint64_t next = it->second.back();
            it->second.pop_back();
            if (it->second.empty())
                adj.erase(it);
            if (next == startKey)
                break;
            chain.push_back(next);
            cur = next;
        }
        if (chain.size() < 3)
            continue;
        ContourLoop loop;
        loop.points.reserve(chain.size());
        for (const auto k : chain)
            loop.points.push_back(edgePoints.at(k));
        if (simplifyAngleDeg > 0.0f)
            SimplifyContour(loop.points, simplifyAngleDeg);
        if (loop.points.size() >= 3)
        {
            loop.signedArea = SignedPolygonArea(loop.points);
            if (std::fabs(loop.signedArea) > 1e-7f)
                outLoops.push_back(std::move(loop));
        }
    }

    if (outLoops.empty())
    {
        error = "ExtractSdf2DContours: no zero-crossing contour found within bounds.";
        return false;
    }
    return true;
}

bool BuildContourExtrudeMesh(const std::vector<ContourLoop>& loops,
    float height,
    float bevel,
    std::uint32_t bevelSegments,
    const std::string& materialSlot,
    float uvWorldScale,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error)
{
    outMesh.Clear();
    const float h = (std::max)(1e-4f, height);
    const float halfH = h * 0.5f;
    const float b = std::clamp(bevel, 0.0f, h * 0.45f);
    const std::uint32_t bSeg = b > 1e-5f ? std::clamp(bevelSegments, 1u, 12u) : 0u;
    const float uvScale = (std::max)(1e-4f, uvWorldScale);
    const std::uint16_t matId = outMesh.materials.Intern(materialSlot);

    const auto groups = BuildPolygonGroups(loops);
    if (groups.empty())
    {
        error = "BuildContourExtrudeMesh: no outer contour loops found.";
        return false;
    }

    auto pushVert = [&](const Vector3f& pos, const Vector3f& nrm, const Vector2f& uv) -> std::uint32_t {
        const auto id = static_cast<std::uint32_t>(outMesh.positions.size());
        outMesh.positions.push_back(pos);
        outMesh.normals.push_back(nrm);
        outMesh.uvs.push_back(uv);
        return id;
    };
    auto pushTri = [&](std::uint32_t a, std::uint32_t bIdx, std::uint32_t c) {
        outMesh.triangles.push_back({{a, bIdx, c}, matId});
    };

    // Build profile ring offsets along (outward normal, z).
    struct RingSlice
    {
        float inset;
        float z;
        float vCoord;
    };
    std::vector<RingSlice> slices;
    const float zBotInner = -halfH + b;
    const float zTopInner = halfH - b;
    float accumV = 0.0f;
    if (bSeg > 0)
    {
        for (std::uint32_t i = 0; i <= bSeg; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(bSeg);
            const float ang = t * (kPi * 0.5f);
            const float inset = b * (1.0f - std::sin(ang));
            const float z = zBotInner - b * std::cos(ang);
            if (i > 0)
                accumV += std::hypot(inset - slices.back().inset, z - slices.back().z) / uvScale;
            slices.push_back({inset, z, accumV});
        }
        accumV += (zTopInner - zBotInner) / uvScale;
        for (std::uint32_t i = 0; i <= bSeg; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(bSeg);
            const float ang = t * (kPi * 0.5f);
            const float inset = b * (1.0f - std::cos(ang));
            const float z = zTopInner + b * std::sin(ang);
            if (i > 0)
                accumV += std::hypot(inset - slices.back().inset, z - slices.back().z) / uvScale;
            slices.push_back({inset, z, accumV});
        }
    }
    else
    {
        slices.push_back({0.0f, -halfH, 0.0f});
        slices.push_back({0.0f, halfH, h / uvScale});
    }

    auto emitSideLoop = [&](const std::vector<Vector2f>& pts, bool isOuter) {
        const std::size_t n = pts.size();
        const auto norms2 = ComputeLoopNormalsOutward(pts, isOuter);
        std::vector<float> arc(n + 1, 0.0f);
        for (std::size_t i = 0; i < n; ++i)
            arc[i + 1] = arc[i] + Length2(pts[(i + 1) % n] - pts[i]) / uvScale;

        const std::size_t numSlices = slices.size();
        const auto base = static_cast<std::uint32_t>(outMesh.positions.size());
        for (std::size_t s = 0; s < numSlices; ++s)
        {
            const auto& sl = slices[s];
            for (std::size_t i = 0; i <= n; ++i)
            {
                const std::size_t k = i % n;
                const Vector2f p2 = pts[k] - norms2[k] * sl.inset;
                const Vector3f n3(norms2[k].x, norms2[k].y, 0.0f);
                pushVert(Vector3f(p2.x, p2.y, sl.z), n3, Vector2f(arc[i], sl.vCoord));
            }
        }
        const std::uint32_t stride = static_cast<std::uint32_t>(n + 1);
        for (std::size_t s = 0; s + 1 < numSlices; ++s)
        {
            for (std::size_t i = 0; i < n; ++i)
            {
                const std::uint32_t a = base + static_cast<std::uint32_t>(s) * stride + static_cast<std::uint32_t>(i);
                const std::uint32_t bIdx = a + 1;
                const std::uint32_t c = a + stride + 1;
                const std::uint32_t d = a + stride;
                pushTri(a, bIdx, c);
                pushTri(a, c, d);
            }
        }
    };

    for (const auto& g : groups)
    {
        std::vector<Vector2f> capVerts;
        std::vector<std::array<std::uint32_t, 3>> capTris;
        // Inset cap loops if beveled so cap joins the bevel ring seamlessly.
        auto insetLoop = [](const std::vector<Vector2f>& pts, bool isOuter, float inset) {
            if (inset <= 1e-6f)
                return pts;
            const auto norms = ComputeLoopNormalsOutward(pts, isOuter);
            std::vector<Vector2f> res = pts;
            for (std::size_t i = 0; i < pts.size(); ++i)
                res[i] = pts[i] - norms[i] * inset;
            return res;
        };
        std::vector<Vector2f> outerCap = insetLoop(g.outer, true, b);
        std::vector<std::vector<Vector2f>> holeCaps;
        for (const auto& hole : g.holes)
            holeCaps.push_back(insetLoop(hole, false, b));

        if (TriangulatePolygonWithHoles(outerCap, holeCaps, capVerts, capTris))
        {
            const auto topBase = static_cast<std::uint32_t>(outMesh.positions.size());
            for (const auto& p : capVerts)
                pushVert(Vector3f(p.x, p.y, halfH), Vector3f::UNIT_Z, Vector2f(p.x / uvScale, p.y / uvScale));
            for (const auto& t : capTris)
                pushTri(topBase + t[0], topBase + t[1], topBase + t[2]);

            const auto botBase = static_cast<std::uint32_t>(outMesh.positions.size());
            for (const auto& p : capVerts)
                pushVert(Vector3f(p.x, p.y, -halfH), -Vector3f::UNIT_Z, Vector2f(p.x / uvScale, p.y / uvScale));
            for (const auto& t : capTris)
                pushTri(botBase + t[0], botBase + t[2], botBase + t[1]);
        }

        emitSideLoop(g.outer, true);
        for (const auto& hole : g.holes)
            emitSideLoop(hole, false);

        if (outMesh.positions.size() > budget.maxVertices || outMesh.triangles.size() > budget.maxTriangles)
        {
            error = "BuildContourExtrudeMesh: exceeded mesh budget.";
            return false;
        }
    }
    return !outMesh.triangles.empty();
}

bool BuildContourLatheMesh(const std::vector<ContourLoop>& loops,
    float axisOffset,
    float sweepDeg,
    std::uint32_t segments,
    const std::string& materialSlot,
    float uvWorldScale,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error)
{
    outMesh.Clear();
    const float sweep = std::clamp(sweepDeg, 1.0f, 360.0f);
    const bool full = sweep >= 359.9f;
    const std::uint32_t segs = std::clamp(segments, 6u, 192u);
    const float uvScale = (std::max)(1e-4f, uvWorldScale);
    const std::uint16_t matId = outMesh.materials.Intern(materialSlot);
    const float sweepRad = sweep * kDegToRad;

    const auto groups = BuildPolygonGroups(loops);
    if (groups.empty())
    {
        error = "BuildContourLatheMesh: no outer contour loops found.";
        return false;
    }

    auto pushVert = [&](const Vector3f& pos, const Vector3f& nrm, const Vector2f& uv) -> std::uint32_t {
        const auto id = static_cast<std::uint32_t>(outMesh.positions.size());
        outMesh.positions.push_back(pos);
        outMesh.normals.push_back(nrm);
        outMesh.uvs.push_back(uv);
        return id;
    };
    auto pushTri = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        outMesh.triangles.push_back({{a, b, c}, matId});
    };

    auto emitLatheLoop = [&](const std::vector<Vector2f>& pts, bool isOuter) {
        const std::size_t n = pts.size();
        const auto norms2 = ComputeLoopNormalsOutward(pts, isOuter);
        std::vector<float> arc(n + 1, 0.0f);
        float avgR = 0.0f;
        for (std::size_t i = 0; i < n; ++i)
        {
            arc[i + 1] = arc[i] + Length2(pts[(i + 1) % n] - pts[i]) / uvScale;
            avgR += (std::max)(0.0f, pts[i].x + axisOffset);
        }
        avgR /= static_cast<float>(n);
        const float uCircum = (std::max)(0.1f, avgR * sweepRad) / uvScale;

        const auto base = static_cast<std::uint32_t>(outMesh.positions.size());
        for (std::uint32_t s = 0; s <= segs; ++s)
        {
            const float frac = static_cast<float>(s) / static_cast<float>(segs);
            const float theta = frac * sweepRad;
            const float ct = std::cos(theta);
            const float st = std::sin(theta);
            const float u = frac * uCircum;
            for (std::size_t i = 0; i <= n; ++i)
            {
                const std::size_t k = i % n;
                const float r = (std::max)(0.0f, pts[k].x + axisOffset);
                const float z = pts[k].y;
                const Vector3f pos(r * ct, r * st, z);
                const Vector3f nrm(norms2[k].x * ct, norms2[k].x * st, norms2[k].y);
                pushVert(pos, nrm, Vector2f(u, arc[i]));
            }
        }
        const std::uint32_t stride = static_cast<std::uint32_t>(n + 1);
        for (std::uint32_t s = 0; s < segs; ++s)
        {
            for (std::size_t i = 0; i < n; ++i)
            {
                const std::uint32_t a = base + s * stride + static_cast<std::uint32_t>(i);
                const std::uint32_t b = a + stride;
                const std::uint32_t c = b + 1;
                const std::uint32_t d = a + 1;
                // Keep outward winding consistent with CCW profile swept CCW around +Z:
                // e_theta = (b-a), profile tangent = (d-a), outward = e_theta x tangent.
                pushTri(a, b, c);
                pushTri(a, c, d);
            }
        }
    };

    for (const auto& g : groups)
    {
        emitLatheLoop(g.outer, true);
        for (const auto& hole : g.holes)
            emitLatheLoop(hole, false);

        if (!full)
        {
            std::vector<Vector2f> capVerts;
            std::vector<std::array<std::uint32_t, 3>> capTris;
            if (TriangulatePolygonWithHoles(g.outer, g.holes, capVerts, capTris))
            {
                // Start cap at theta = 0 (normal = -Y).
                const auto sBase = static_cast<std::uint32_t>(outMesh.positions.size());
                for (const auto& p : capVerts)
                {
                    const float r = (std::max)(0.0f, p.x + axisOffset);
                    pushVert(Vector3f(r, 0.0f, p.y), -Vector3f::UNIT_Y, Vector2f(p.x / uvScale, p.y / uvScale));
                }
                for (const auto& t : capTris)
                    pushTri(sBase + t[0], sBase + t[1], sBase + t[2]);

                // End cap at theta = sweepRad (normal = (-sin, cos, 0)).
                const float ct = std::cos(sweepRad);
                const float st = std::sin(sweepRad);
                const Vector3f endNrm(-st, ct, 0.0f);
                const auto eBase = static_cast<std::uint32_t>(outMesh.positions.size());
                for (const auto& p : capVerts)
                {
                    const float r = (std::max)(0.0f, p.x + axisOffset);
                    pushVert(Vector3f(r * ct, r * st, p.y), endNrm, Vector2f(p.x / uvScale, p.y / uvScale));
                }
                for (const auto& t : capTris)
                    pushTri(eBase + t[0], eBase + t[2], eBase + t[1]);
            }
        }
        if (outMesh.positions.size() > budget.maxVertices || outMesh.triangles.size() > budget.maxTriangles)
        {
            error = "BuildContourLatheMesh: exceeded mesh budget.";
            return false;
        }
    }
    return !outMesh.triangles.empty();
}

} // namespace Aurora::MeshGen
