#include "Render/MeshGen/Sdf3D.h"
#include "Render/MeshGen/SdfNoise.h"
#include "Scene/Transform.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Aurora::MeshGen
{
namespace
{

inline float Length2(float x, float y) { return std::sqrt(x * x + y * y); }

inline Vector3f NormalizeSafe(const Vector3f& v, const Vector3f& fallback = Vector3f::UNIT_Z)
{
    const float lenSq = v.LengthSQ();
    if (lenSq > 1e-12f && std::isfinite(lenSq))
        return v * (1.0f / std::sqrt(lenSq));
    return fallback;
}

inline Vector3f RotateAroundAxis(const Vector3f& v, const Vector3f& axisUnit, float angleRad)
{
    const float c = std::cos(angleRad);
    const float s = std::sin(angleRad);
    return v * c + Vector3f::Cross(axisUnit, v) * s + axisUnit * (Vector3f::Dot(axisUnit, v) * (1.0f - c));
}

inline AABB CombineIntersectBounds(const AABB& a, const AABB& b)
{
    if (!IsValidAabb3(a))
        return b;
    if (!IsValidAabb3(b))
        return a;
    AABB out(
        Vector3f((std::max)(a.vMin.x, b.vMin.x), (std::max)(a.vMin.y, b.vMin.y), (std::max)(a.vMin.z, b.vMin.z)),
        Vector3f((std::min)(a.vMax.x, b.vMax.x), (std::min)(a.vMax.y, b.vMax.y), (std::min)(a.vMax.z, b.vMax.z)));
    return IsValidAabb3(out) ? out : a;
}

// ============================================================================
// 3D Primitives
// ============================================================================

class Sphere3DNode final : public Sdf3DNode
{
public:
    explicit Sphere3DNode(float r) : r_((std::max)(1e-4f, r)) {}
    SdfSample Eval(const Vector3f& p) const override { return {p.Length() - r_, 0}; }
    AABB EstimateBounds() const override { return {{-r_, -r_, -r_}, {r_, r_, r_}}; }

private:
    float r_;
};

class Box3DNode final : public Sdf3DNode
{
public:
    Box3DNode(const Vector3f& size, float round)
        : half_((std::max)(1e-4f, size.x) * 0.5f, (std::max)(1e-4f, size.y) * 0.5f, (std::max)(1e-4f, size.z) * 0.5f),
          round_(std::clamp(round, 0.0f, (std::min)((std::min)(half_.x, half_.y), half_.z) * 0.99f))
    {
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const float qx = std::fabs(p.x) - (half_.x - round_);
        const float qy = std::fabs(p.y) - (half_.y - round_);
        const float qz = std::fabs(p.z) - (half_.z - round_);
        const float ox = (std::max)(qx, 0.0f);
        const float oy = (std::max)(qy, 0.0f);
        const float oz = (std::max)(qz, 0.0f);
        const float ext = std::sqrt(ox * ox + oy * oy + oz * oz);
        const float intr = (std::min)((std::max)(qx, (std::max)(qy, qz)), 0.0f);
        return {ext + intr - round_, 0};
    }
    AABB EstimateBounds() const override { return {{-half_.x, -half_.y, -half_.z}, half_}; }

private:
    Vector3f half_;
    float round_;
};

class Cylinder3DNode final : public Sdf3DNode
{
public:
    Cylinder3DNode(float radius, float height, float round)
        : r_((std::max)(1e-4f, radius)),
          halfH_((std::max)(1e-4f, height) * 0.5f),
          round_(std::clamp(round, 0.0f, (std::min)(r_, halfH_) * 0.99f))
    {
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const float dx = Length2(p.x, p.y) - (r_ - round_);
        const float dy = std::fabs(p.z) - (halfH_ - round_);
        const float ext = Length2((std::max)(dx, 0.0f), (std::max)(dy, 0.0f));
        const float intr = (std::min)((std::max)(dx, dy), 0.0f);
        return {ext + intr - round_, 0};
    }
    AABB EstimateBounds() const override { return {{-r_, -r_, -halfH_}, {r_, r_, halfH_}}; }

private:
    float r_, halfH_, round_;
};

class CappedCone3DNode final : public Sdf3DNode
{
public:
    CappedCone3DNode(float rBot, float rTop, float height)
        : r1_((std::max)(0.0f, rBot)), r2_((std::max)(0.0f, rTop)), halfH_((std::max)(1e-4f, height) * 0.5f)
    {
        if (r1_ < 1e-4f && r2_ < 1e-4f)
            r1_ = 1e-4f;
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        // Inigo Quilez exact capped cone SDF aligned along Z axis.
        const float qx = Length2(p.x, p.y);
        const float qy = p.z;
        const Vector2f k1(r2_, halfH_);
        const Vector2f k2(r2_ - r1_, 2.0f * halfH_);
        const Vector2f ca(qx - (std::min)(qx, qy < 0.0f ? r1_ : r2_), std::fabs(qy) - halfH_);
        const float k2LenSq = k2.x * k2.x + k2.y * k2.y;
        const float t = k2LenSq > 1e-12f
            ? std::clamp(((k1.x - qx) * k2.x + (k1.y - qy) * k2.y) / k2LenSq, 0.0f, 1.0f)
            : 0.0f;
        const Vector2f cb(qx - k1.x + k2.x * t, qy - k1.y + k2.y * t);
        const float s = (cb.x < 0.0f && ca.y < 0.0f) ? -1.0f : 1.0f;
        return {s * std::sqrt((std::max)(0.0f, (std::min)(ca.LengthSQ(), cb.LengthSQ()))), 0};
    }
    AABB EstimateBounds() const override
    {
        const float mr = (std::max)(r1_, r2_);
        return {{-mr, -mr, -halfH_}, {mr, mr, halfH_}};
    }

private:
    float r1_, r2_, halfH_;
};

class Torus3DNode final : public Sdf3DNode
{
public:
    Torus3DNode(float majorR, float minorR)
        : major_((std::max)(1e-4f, majorR)), minor_((std::max)(1e-4f, minorR))
    {
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const float qx = Length2(p.x, p.y) - major_;
        return {Length2(qx, p.z) - minor_, 0};
    }
    AABB EstimateBounds() const override
    {
        const float r = major_ + minor_;
        return {{-r, -r, -minor_}, {r, r, minor_}};
    }

private:
    float major_, minor_;
};

class Capsule3DNode final : public Sdf3DNode
{
public:
    Capsule3DNode(const Vector3f& a, const Vector3f& b, float r)
        : a_(a), b_(b), r_((std::max)(1e-4f, r))
    {
        bounds_.Merge(a_);
        bounds_.Merge(b_);
        bounds_ = ExpandAabb3(bounds_, r_);
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const Vector3f pa = p - a_;
        const Vector3f ba = b_ - a_;
        const float bb = ba.LengthSQ();
        const float h = bb > 1e-12f ? std::clamp(Vector3f::Dot(pa, ba) / bb, 0.0f, 1.0f) : 0.0f;
        return {(pa - ba * h).Length() - r_, 0};
    }
    AABB EstimateBounds() const override { return bounds_; }

private:
    Vector3f a_, b_;
    float r_;
    AABB bounds_;
};

class Ellipsoid3DNode final : public Sdf3DNode
{
public:
    explicit Ellipsoid3DNode(const Vector3f& radii)
        : r_((std::max)(1e-4f, radii.x), (std::max)(1e-4f, radii.y), (std::max)(1e-4f, radii.z))
    {
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const Vector3f q0(p.x / r_.x, p.y / r_.y, p.z / r_.z);
        const float k0 = q0.Length();
        if (k0 < 1e-6f)
            return {-(std::min)((std::min)(r_.x, r_.y), r_.z), 0};
        const Vector3f q1(p.x / (r_.x * r_.x), p.y / (r_.y * r_.y), p.z / (r_.z * r_.z));
        const float k1 = q1.Length();
        return {k0 * (k0 - 1.0f) / (std::max)(k1, 1e-6f), 0};
    }
    AABB EstimateBounds() const override { return {{-r_.x, -r_.y, -r_.z}, r_}; }
    float Lipschitz() const override
    {
        const float hi = (std::max)((std::max)(r_.x, r_.y), r_.z);
        const float lo = (std::min)((std::min)(r_.x, r_.y), r_.z);
        return hi / lo;
    }

private:
    Vector3f r_;
};

class Plane3DNode final : public Sdf3DNode
{
public:
    Plane3DNode(const Vector3f& normal, float offset)
        : n_(NormalizeSafe(normal, Vector3f::UNIT_Z)), offset_(offset)
    {
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        return {Vector3f::Dot(p, n_) - offset_, 0};
    }
    AABB EstimateBounds() const override { return {}; }

private:
    Vector3f n_;
    float offset_;
};

// ============================================================================
// 2D / Heightfield -> 3D Elevation Nodes
// ============================================================================

class Extrude2DNode final : public Sdf3DNode
{
public:
    Extrude2DNode(Sdf2DPtr profile, float height, float bevel)
        : profile_(std::move(profile)),
          halfH_((std::max)(1e-4f, height) * 0.5f),
          bevel_(std::clamp(bevel, 0.0f, halfH_ * 0.9f))
    {
        const AABB2D b2 = profile_->EstimateBounds();
        bounds_ = AABB(Vector3f(b2.vMin.x, b2.vMin.y, -halfH_), Vector3f(b2.vMax.x, b2.vMax.y, halfH_));
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const float d2 = profile_->Eval(Vector2f(p.x, p.y)) + bevel_;
        const float wz = std::fabs(p.z) - (halfH_ - bevel_);
        const float ext = Length2((std::max)(d2, 0.0f), (std::max)(wz, 0.0f));
        const float intr = (std::min)((std::max)(d2, wz), 0.0f);
        return {ext + intr - bevel_, 0};
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return profile_->Lipschitz(); }

private:
    Sdf2DPtr profile_;
    float halfH_, bevel_;
    AABB bounds_;
};

class Lathe2DNode final : public Sdf3DNode
{
public:
    Lathe2DNode(Sdf2DPtr profile, float axisOffset, float sweepDeg)
        : profile_(std::move(profile)),
          offset_(axisOffset),
          sweepRad_(std::clamp(sweepDeg, 1.0f, 360.0f) * kDegToRad),
          full_(sweepDeg >= 359.9f)
    {
        const AABB2D b2 = profile_->EstimateBounds();
        const float maxR = (std::max)(0.05f, (std::max)(std::fabs(b2.vMin.x + offset_), std::fabs(b2.vMax.x + offset_)));
        bounds_ = AABB(Vector3f(-maxR, -maxR, b2.vMin.y), Vector3f(maxR, maxR, b2.vMax.y));
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const float r = Length2(p.x, p.y);
        float d = profile_->Eval(Vector2f(r - offset_, p.z));
        if (!full_)
        {
            // Wedge clip between angle 0 and sweepRad around +Z.
            const float a = std::atan2(p.y, p.x);
            const float ang = a < 0.0f ? (a + kTwoPi) : a;
            if (ang > sweepRad_)
            {
                const float d0 = -p.y;
                const float d1 = p.x * std::sin(sweepRad_) - p.y * std::cos(sweepRad_);
                const float wedge = sweepRad_ <= kPi ? (std::max)(d0, d1) : (std::min)(d0, d1);
                d = (std::max)(d, wedge);
            }
        }
        return {d, 0};
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return profile_->Lipschitz(); }

private:
    Sdf2DPtr profile_;
    float offset_, sweepRad_;
    bool full_;
    AABB bounds_;
};

class Sweep2DNode final : public Sdf3DNode
{
public:
    Sweep2DNode(Sdf2DPtr profile, std::vector<Vector3f> controlPts, bool closed,
        int subdivisions, float scaleStart, float scaleEnd, float twistDeg, bool capEnds)
        : profile_(std::move(profile)),
          closed_(closed),
          scaleStart_((std::max)(0.01f, scaleStart)),
          scaleEnd_((std::max)(0.01f, scaleEnd)),
          twistRad_(twistDeg * kDegToRad),
          capEnds_(capEnds)
    {
        BuildFrames(controlPts, std::clamp(subdivisions, 1, 32));
    }

    SdfSample Eval(const Vector3f& p) const override
    {
        if (samples_.size() < 2)
            return {1e6f, 0};
        // Find nearest segment along polyline.
        float bestDistSq = std::numeric_limits<float>::infinity();
        std::size_t bestSeg = 0;
        float bestT = 0.0f;
        const std::size_t segCount = samples_.size() - 1;
        for (std::size_t i = 0; i < segCount; ++i)
        {
            const Vector3f ab = samples_[i + 1].pos - samples_[i].pos;
            const float abLenSq = ab.LengthSQ();
            const float t = abLenSq > 1e-12f ? std::clamp(Vector3f::Dot(p - samples_[i].pos, ab) / abLenSq, 0.0f, 1.0f) : 0.0f;
            const Vector3f closest = samples_[i].pos + ab * t;
            const float dSq = (p - closest).LengthSQ();
            if (dSq < bestDistSq)
            {
                bestDistSq = dSq;
                bestSeg = i;
                bestT = t;
            }
        }
        const auto& s0 = samples_[bestSeg];
        const auto& s1 = samples_[bestSeg + 1];
        const Vector3f origin = s0.pos + (s1.pos - s0.pos) * bestT;
        const Vector3f tang = NormalizeSafe(s0.tangent + (s1.tangent - s0.tangent) * bestT, s0.tangent);
        Vector3f right = s0.right + (s1.right - s0.right) * bestT;
        right = NormalizeSafe(right - tang * Vector3f::Dot(right, tang), s0.right);
        const Vector3f up = NormalizeSafe(Vector3f::Cross(tang, right), s0.up);

        const float arcFrac = s0.arcFrac + (s1.arcFrac - s0.arcFrac) * bestT;
        const float sc = scaleStart_ + (scaleEnd_ - scaleStart_) * arcFrac;
        const float twist = twistRad_ * arcFrac;
        const Vector3f rel = p - origin;
        float u = Vector3f::Dot(rel, right);
        float v = Vector3f::Dot(rel, up);
        const float ct = std::cos(-twist);
        const float st = std::sin(-twist);
        const float ru = ct * u - st * v;
        const float rv = st * u + ct * v;
        float d2 = profile_->Eval(Vector2f(ru / sc, rv / sc)) * sc;

        if (!closed_ && capEnds_)
        {
            float axial = 0.0f;
            if (bestSeg == 0 && bestT <= 0.0f)
                axial = -Vector3f::Dot(rel, tang);
            else if (bestSeg + 1 == segCount && bestT >= 1.0f)
                axial = Vector3f::Dot(rel, tang);
            if (axial > 0.0f)
            {
                const float ext = Length2((std::max)(d2, 0.0f), axial);
                return {ext + (std::min)(d2, 0.0f), 0};
            }
        }
        return {d2, 0};
    }

    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return profile_->Lipschitz() * 1.4f; }

private:
    struct Frame
    {
        Vector3f pos;
        Vector3f tangent;
        Vector3f right;
        Vector3f up;
        float arcFrac = 0.0f;
    };

    void BuildFrames(const std::vector<Vector3f>& ctrl, int subdivs)
    {
        if (ctrl.size() < 2)
            return;
        std::vector<Vector3f> pts;
        const std::size_t n = ctrl.size();
        auto getCtrl = [&](std::ptrdiff_t idx) -> Vector3f {
            if (closed_)
            {
                const std::ptrdiff_t m = static_cast<std::ptrdiff_t>(n);
                return ctrl[static_cast<std::size_t>((idx % m + m) % m)];
            }
            return ctrl[static_cast<std::size_t>(std::clamp(idx, std::ptrdiff_t{0}, static_cast<std::ptrdiff_t>(n - 1)))];
        };
        const std::size_t segs = closed_ ? n : (n - 1);
        for (std::size_t i = 0; i < segs; ++i)
        {
            const Vector3f p0 = getCtrl(static_cast<std::ptrdiff_t>(i) - 1);
            const Vector3f p1 = getCtrl(static_cast<std::ptrdiff_t>(i));
            const Vector3f p2 = getCtrl(static_cast<std::ptrdiff_t>(i) + 1);
            const Vector3f p3 = getCtrl(static_cast<std::ptrdiff_t>(i) + 2);
            for (int k = 0; k < subdivs; ++k)
            {
                const float t = static_cast<float>(k) / static_cast<float>(subdivs);
                const float t2 = t * t;
                const float t3 = t2 * t;
                const Vector3f pos = ((p1 * 2.0f) + (p2 - p0) * t +
                    (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * t2 +
                    (-p0 + p1 * 3.0f - p2 * 3.0f + p3) * t3) * 0.5f;
                pts.push_back(pos);
            }
        }
        if (closed_)
            pts.push_back(pts.front());
        else
            pts.push_back(ctrl.back());

        // Compute arc length & Rotation-Minimizing (Bishop) frames.
        samples_.resize(pts.size());
        float totalLen = 0.0f;
        for (std::size_t i = 0; i < pts.size(); ++i)
        {
            samples_[i].pos = pts[i];
            if (i > 0)
                totalLen += (pts[i] - pts[i - 1]).Length();
            samples_[i].arcFrac = totalLen;
        }
        totalLen = (std::max)(1e-4f, totalLen);
        for (std::size_t i = 0; i < pts.size(); ++i)
        {
            samples_[i].arcFrac /= totalLen;
            Vector3f t;
            if (i == 0) t = pts[1] - pts[0];
            else if (i + 1 == pts.size()) t = pts[i] - pts[i - 1];
            else t = pts[i + 1] - pts[i - 1];
            samples_[i].tangent = NormalizeSafe(t, Vector3f::UNIT_X);
        }

        // Seed initial orthogonal frame.
        const Vector3f t0 = samples_[0].tangent;
        const Vector3f refUp = std::fabs(t0.z) < 0.9f ? Vector3f::UNIT_Z : Vector3f::UNIT_Y;
        samples_[0].right = NormalizeSafe(Vector3f::Cross(refUp, t0), Vector3f::UNIT_X);
        samples_[0].up = NormalizeSafe(Vector3f::Cross(t0, samples_[0].right), Vector3f::UNIT_Z);

        // Double reflection method for Rotation-Minimizing Frame transport.
        for (std::size_t i = 0; i + 1 < samples_.size(); ++i)
        {
            const auto& f0 = samples_[i];
            auto& f1 = samples_[i + 1];
            const Vector3f v1 = f1.pos - f0.pos;
            const float c1 = v1.LengthSQ();
            if (c1 < 1e-10f)
            {
                f1.right = f0.right;
                f1.up = f0.up;
                continue;
            }
            const Vector3f rL = f0.right - v1 * (2.0f / c1 * Vector3f::Dot(v1, f0.right));
            const Vector3f tL = f0.tangent - v1 * (2.0f / c1 * Vector3f::Dot(v1, f0.tangent));
            const Vector3f v2 = f1.tangent - tL;
            const float c2 = v2.LengthSQ();
            const Vector3f r1 = c2 > 1e-10f
                ? (rL - v2 * (2.0f / c2 * Vector3f::Dot(v2, rL)))
                : rL;
            f1.right = NormalizeSafe(r1 - f1.tangent * Vector3f::Dot(r1, f1.tangent), f0.right);
            f1.up = NormalizeSafe(Vector3f::Cross(f1.tangent, f1.right), f0.up);
        }

        const AABB2D pBounds = profile_->EstimateBounds();
        float maxProfR = 0.0f;
        const Vector2f cs[4] = {pBounds.vMin, {pBounds.vMax.x, pBounds.vMin.y}, pBounds.vMax, {pBounds.vMin.x, pBounds.vMax.y}};
        for (const auto& c : cs)
            maxProfR = (std::max)(maxProfR, c.Length());
        maxProfR *= (std::max)(scaleStart_, scaleEnd_);
        bounds_.Reset();
        for (const auto& s : samples_)
            bounds_.Merge(s.pos);
        bounds_ = ExpandAabb3(bounds_, maxProfR);
    }

    Sdf2DPtr profile_;
    bool closed_;
    float scaleStart_, scaleEnd_, twistRad_;
    bool capEnds_;
    std::vector<Frame> samples_;
    AABB bounds_;
};

class Loft2DNode final : public Sdf3DNode
{
public:
    Loft2DNode(std::vector<Sdf2DPtr> profiles, std::vector<float> heights)
    {
        std::vector<std::pair<float, Sdf2DPtr>> pairs;
        const std::size_t n = (std::min)(profiles.size(), heights.size());
        pairs.reserve(n);
        for (std::size_t i = 0; i < n; ++i)
            pairs.emplace_back(heights[i], std::move(profiles[i]));
        std::sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (auto& pr : pairs)
        {
            heights_.push_back(pr.first);
            profiles_.push_back(std::move(pr.second));
            const AABB2D b2 = profiles_.back()->EstimateBounds();
            bounds_.Merge(Vector3f(b2.vMin.x, b2.vMin.y, pr.first));
            bounds_.Merge(Vector3f(b2.vMax.x, b2.vMax.y, pr.first));
        }
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        if (profiles_.empty())
            return {1e6f, 0};
        const Vector2f xy(p.x, p.y);
        float d2 = 0.0f;
        if (p.z <= heights_.front())
            d2 = profiles_.front()->Eval(xy);
        else if (p.z >= heights_.back())
            d2 = profiles_.back()->Eval(xy);
        else
        {
            std::size_t hi = 1;
            while (hi + 1 < heights_.size() && p.z > heights_[hi])
                ++hi;
            const std::size_t lo = hi - 1;
            const float span = (std::max)(1e-5f, heights_[hi] - heights_[lo]);
            const float t = std::clamp((p.z - heights_[lo]) / span, 0.0f, 1.0f);
            d2 = profiles_[lo]->Eval(xy) * (1.0f - t) + profiles_[hi]->Eval(xy) * t;
        }
        const float midZ = 0.5f * (heights_.front() + heights_.back());
        const float halfH = 0.5f * (heights_.back() - heights_.front());
        const float wz = std::fabs(p.z - midZ) - halfH;
        const float ext = Length2((std::max)(d2, 0.0f), (std::max)(wz, 0.0f));
        return {ext + (std::min)((std::max)(d2, wz), 0.0f), 0};
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return 1.5f; }

private:
    std::vector<Sdf2DPtr> profiles_;
    std::vector<float> heights_;
    AABB bounds_;
};

class Heightfield3DNode final : public Sdf3DNode
{
public:
    Heightfield3DNode(Height2DPtr height, const Vector2f& sizeXY, float baseZ, float scaleZ,
        float thickness, float stepScale)
        : height_(std::move(height)),
          halfXY_((std::max)(0.01f, sizeXY.x) * 0.5f, (std::max)(0.01f, sizeXY.y) * 0.5f),
          baseZ_(baseZ),
          scaleZ_(scaleZ),
          thickness_((std::max)(0.0f, thickness)),
          stepScale_(std::clamp(stepScale, 0.1f, 1.0f))
    {
        const float loZ = baseZ_ + (std::min)(scaleZ_ * height_->MinVal(), scaleZ_ * height_->MaxVal()) -
            (thickness_ > 0.0f ? thickness_ : 1.0f);
        const float hiZ = baseZ_ + (std::max)(scaleZ_ * height_->MinVal(), scaleZ_ * height_->MaxVal());
        bounds_ = AABB(Vector3f(-halfXY_.x, -halfXY_.y, loZ), Vector3f(halfXY_.x, halfXY_.y, hiZ));
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const float h = baseZ_ + scaleZ_ * ClampFinite(height_->Eval(Vector2f(p.x, p.y)));
        float dZ = p.z - h;
        if (thickness_ > 0.0f)
            dZ = (std::max)(dZ, (h - thickness_) - p.z);
        const float bx = std::fabs(p.x) - halfXY_.x;
        const float by = std::fabs(p.y) - halfXY_.y;
        const float dBox = (std::max)(bx, by);
        return {(std::max)(dZ * stepScale_, dBox), 0};
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override
    {
        return (std::max)(1.0f, std::fabs(scaleZ_) * height_->Lipschitz() * stepScale_);
    }

private:
    Height2DPtr height_;
    Vector2f halfXY_;
    float baseZ_, scaleZ_, thickness_, stepScale_;
    AABB bounds_;
};

// ============================================================================
// 3D Boolean & Domain Modifiers
// ============================================================================

class Bool3DNode final : public Sdf3DNode
{
public:
    Bool3DNode(SdfBoolOp op, Sdf3DPtr a, Sdf3DPtr b, float k)
        : op_(op), a_(std::move(a)), b_(std::move(b)), k_((std::max)(0.0f, k))
    {
        const AABB ba = a_->EstimateBounds();
        const AABB bb = b_->EstimateBounds();
        if (op_ == SdfBoolOp::Union || op_ == SdfBoolOp::SmoothUnion)
        {
            bounds_ = ba;
            if (IsValidAabb3(bb)) bounds_.Merge(bb);
            if (op_ == SdfBoolOp::SmoothUnion) bounds_ = ExpandAabb3(bounds_, k_);
        }
        else if (op_ == SdfBoolOp::Intersect || op_ == SdfBoolOp::SmoothIntersect)
        {
            bounds_ = CombineIntersectBounds(ba, bb);
        }
        else
        {
            bounds_ = op_ == SdfBoolOp::SmoothSubtract ? ExpandAabb3(ba, k_) : ba;
        }
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const SdfSample sa = a_->Eval(p);
        const SdfSample sb = b_->Eval(p);
        switch (op_)
        {
        case SdfBoolOp::Union: return UnionSample(sa, sb);
        case SdfBoolOp::Subtract: return SubtractSample(sa, sb);
        case SdfBoolOp::Intersect: return IntersectSample(sa, sb);
        case SdfBoolOp::SmoothUnion: return SmoothUnionSample(sa, sb, k_);
        case SdfBoolOp::SmoothSubtract: return SmoothSubtractSample(sa, sb, k_);
        case SdfBoolOp::SmoothIntersect: return SmoothIntersectSample(sa, sb, k_);
        }
        return sa;
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return (std::max)(a_->Lipschitz(), b_->Lipschitz()); }

private:
    SdfBoolOp op_;
    Sdf3DPtr a_, b_;
    float k_;
    AABB bounds_;
};

class Transform3DNode final : public Sdf3DNode
{
public:
    Transform3DNode(Sdf3DPtr src, const Vector3f& t, const Vector3f& eulerDeg, const Vector3f& s)
        : src_(std::move(src)),
          t_(t),
          scale_((std::max)(1e-4f, s.x), (std::max)(1e-4f, s.y), (std::max)(1e-4f, s.z))
    {
        Transform xf;
        xf.SetEulerDegrees(eulerDeg);
        rot_ = xf.GetRotation();
        invRot_ = rot_.Inverse();
        minScale_ = (std::min)((std::min)(scale_.x, scale_.y), scale_.z);
        maxScale_ = (std::max)((std::max)(scale_.x, scale_.y), scale_.z);

        const AABB sb = src_->EstimateBounds();
        if (IsValidAabb3(sb))
        {
            const Vector3f mn = sb.vMin;
            const Vector3f mx = sb.vMax;
            const Vector3f corners[8] = {
                {mn.x, mn.y, mn.z}, {mx.x, mn.y, mn.z}, {mx.x, mx.y, mn.z}, {mn.x, mx.y, mn.z},
                {mn.x, mn.y, mx.z}, {mx.x, mn.y, mx.z}, {mx.x, mx.y, mx.z}, {mn.x, mx.y, mx.z},
            };
            for (const auto& c : corners)
            {
                const Vector3f sc(c.x * scale_.x, c.y * scale_.y, c.z * scale_.z);
                bounds_.Merge(rot_.Transform(sc) + t_);
            }
        }
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const Vector3f local = invRot_.Transform(p - t_);
        SdfSample s = src_->Eval(Vector3f(local.x / scale_.x, local.y / scale_.y, local.z / scale_.z));
        s.dist *= minScale_;
        return s;
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz() * (maxScale_ / minScale_); }

private:
    Sdf3DPtr src_;
    Vector3f t_, scale_;
    Quaternionf rot_, invRot_;
    float minScale_, maxScale_;
    AABB bounds_;
};

class Round3DNode final : public Sdf3DNode
{
public:
    Round3DNode(Sdf3DPtr src, float r) : src_(std::move(src)), r_((std::max)(0.0f, r))
    {
        bounds_ = ExpandAabb3(src_->EstimateBounds(), r_);
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        SdfSample s = src_->Eval(p);
        s.dist -= r_;
        return s;
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf3DPtr src_;
    float r_;
    AABB bounds_;
};

class Shell3DNode final : public Sdf3DNode
{
public:
    Shell3DNode(Sdf3DPtr src, float thickness)
        : src_(std::move(src)), half_((std::max)(1e-4f, thickness) * 0.5f)
    {
        bounds_ = ExpandAabb3(src_->EstimateBounds(), half_);
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        SdfSample s = src_->Eval(p);
        s.dist = std::fabs(s.dist) - half_;
        return s;
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf3DPtr src_;
    float half_;
    AABB bounds_;
};

class Mirror3DNode final : public Sdf3DNode
{
public:
    Mirror3DNode(Sdf3DPtr src, int axis, float offset)
        : src_(std::move(src)), axis_(std::clamp(axis, 0, 2)), offset_(offset)
    {
        bounds_ = src_->EstimateBounds();
        if (IsValidAabb3(bounds_))
        {
            Vector3f lo = bounds_.vMin;
            Vector3f hi = bounds_.vMax;
            lo[axis_] = 2.0f * offset_ - bounds_.vMax[axis_];
            hi[axis_] = 2.0f * offset_ - bounds_.vMin[axis_];
            bounds_.Merge(lo);
            bounds_.Merge(hi);
        }
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        Vector3f q = p;
        q[axis_] = offset_ + std::fabs(p[axis_] - offset_);
        return src_->Eval(q);
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf3DPtr src_;
    int axis_;
    float offset_;
    AABB bounds_;
};

class Repeat3DNode final : public Sdf3DNode
{
public:
    Repeat3DNode(Sdf3DPtr src, const Vector3f& spacing, const Vector3f& cMin, const Vector3f& cMax)
        : src_(std::move(src)),
          spacing_((std::max)(1e-4f, spacing.x), (std::max)(1e-4f, spacing.y), (std::max)(1e-4f, spacing.z)),
          cMin_((std::min)(cMin.x, cMax.x), (std::min)(cMin.y, cMax.y), (std::min)(cMin.z, cMax.z)),
          cMax_((std::max)(cMin.x, cMax.x), (std::max)(cMin.y, cMax.y), (std::max)(cMin.z, cMax.z))
    {
        const AABB sb = src_->EstimateBounds();
        if (IsValidAabb3(sb))
        {
            bounds_.Merge(Vector3f(
                sb.vMin.x + cMin_.x * spacing_.x,
                sb.vMin.y + cMin_.y * spacing_.y,
                sb.vMin.z + cMin_.z * spacing_.z));
            bounds_.Merge(Vector3f(
                sb.vMax.x + cMax_.x * spacing_.x,
                sb.vMax.y + cMax_.y * spacing_.y,
                sb.vMax.z + cMax_.z * spacing_.z));
        }
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const float ix = std::clamp(std::round(p.x / spacing_.x), cMin_.x, cMax_.x);
        const float iy = std::clamp(std::round(p.y / spacing_.y), cMin_.y, cMax_.y);
        const float iz = std::clamp(std::round(p.z / spacing_.z), cMin_.z, cMax_.z);
        return src_->Eval(Vector3f(p.x - spacing_.x * ix, p.y - spacing_.y * iy, p.z - spacing_.z * iz));
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf3DPtr src_;
    Vector3f spacing_, cMin_, cMax_;
    AABB bounds_;
};

class PolarRepeat3DNode final : public Sdf3DNode
{
public:
    PolarRepeat3DNode(Sdf3DPtr src, int count, int axis, float offsetDeg)
        : src_(std::move(src)), count_(std::clamp(count, 2, 128)),
          axis_(std::clamp(axis, 0, 2)), offsetRad_(offsetDeg * kDegToRad)
    {
        const AABB sb = src_->EstimateBounds();
        if (IsValidAabb3(sb))
        {
            const int a0 = (axis_ + 1) % 3;
            const int a1 = (axis_ + 2) % 3;
            const float m0 = (std::max)(std::fabs(sb.vMin[a0]), std::fabs(sb.vMax[a0]));
            const float m1 = (std::max)(std::fabs(sb.vMin[a1]), std::fabs(sb.vMax[a1]));
            const float rMax = Length2(m0, m1);
            Vector3f lo, hi;
            lo[axis_] = sb.vMin[axis_];
            hi[axis_] = sb.vMax[axis_];
            lo[a0] = -rMax; hi[a0] = rMax;
            lo[a1] = -rMax; hi[a1] = rMax;
            bounds_ = AABB(lo, hi);
        }
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const int a0 = (axis_ + 1) % 3;
        const int a1 = (axis_ + 2) % 3;
        const float sector = kTwoPi / static_cast<float>(count_);
        const float r = Length2(p[a0], p[a1]);
        float a = std::atan2(p[a1], p[a0]) - offsetRad_;
        a = std::fmod(a + sector * 0.5f, sector);
        if (a < 0.0f) a += sector;
        a -= sector * 0.5f;
        Vector3f q = p;
        q[a0] = r * std::cos(a);
        q[a1] = r * std::sin(a);
        return src_->Eval(q);
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf3DPtr src_;
    int count_, axis_;
    float offsetRad_;
    AABB bounds_;
};

class Bend3DNode final : public Sdf3DNode
{
public:
    Bend3DNode(Sdf3DPtr src, float angleDeg, int axis, int bendAxis)
        : src_(std::move(src)),
          k_(angleDeg * kDegToRad),
          axis_(std::clamp(axis, 0, 2)),
          bendAxis_(std::clamp(bendAxis, 0, 2))
    {
        if (bendAxis_ == axis_)
            bendAxis_ = (axis_ + 2) % 3;
        const AABB sb = src_->EstimateBounds();
        if (IsValidAabb3(sb))
        {
            const float diag = (sb.vMax - sb.vMin).Length();
            const Vector3f center = (sb.vMin + sb.vMax) * 0.5f;
            bounds_ = AABB(center - Vector3f(diag, diag, diag) * 0.65f,
                center + Vector3f(diag, diag, diag) * 0.65f);
        }
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const float c = std::cos(k_ * p[axis_]);
        const float s = std::sin(k_ * p[axis_]);
        Vector3f q = p;
        q[axis_] = c * p[axis_] - s * p[bendAxis_];
        q[bendAxis_] = s * p[axis_] + c * p[bendAxis_];
        SdfSample res = src_->Eval(q);
        res.dist *= 0.7f;
        return res;
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz() * 1.6f; }

private:
    Sdf3DPtr src_;
    float k_;
    int axis_, bendAxis_;
    AABB bounds_;
};

class Twist3DNode final : public Sdf3DNode
{
public:
    Twist3DNode(Sdf3DPtr src, float rateDegPerMeter, int axis)
        : src_(std::move(src)), k_(rateDegPerMeter * kDegToRad), axis_(std::clamp(axis, 0, 2))
    {
        const AABB sb = src_->EstimateBounds();
        if (IsValidAabb3(sb))
        {
            const int a0 = (axis_ + 1) % 3;
            const int a1 = (axis_ + 2) % 3;
            const float r = Length2((std::max)(std::fabs(sb.vMin[a0]), std::fabs(sb.vMax[a0])),
                (std::max)(std::fabs(sb.vMin[a1]), std::fabs(sb.vMax[a1])));
            Vector3f lo, hi;
            lo[axis_] = sb.vMin[axis_]; hi[axis_] = sb.vMax[axis_];
            lo[a0] = -r; hi[a0] = r;
            lo[a1] = -r; hi[a1] = r;
            bounds_ = AABB(lo, hi);
        }
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const int a0 = (axis_ + 1) % 3;
        const int a1 = (axis_ + 2) % 3;
        const float ang = k_ * p[axis_];
        const float c = std::cos(ang);
        const float s = std::sin(ang);
        Vector3f q = p;
        q[a0] = c * p[a0] - s * p[a1];
        q[a1] = s * p[a0] + c * p[a1];
        SdfSample res = src_->Eval(q);
        res.dist *= 0.75f;
        return res;
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override { return src_->Lipschitz() * 1.5f; }

private:
    Sdf3DPtr src_;
    float k_;
    int axis_;
    AABB bounds_;
};

class Taper3DNode final : public Sdf3DNode
{
public:
    Taper3DNode(Sdf3DPtr src, float sBot, float sTop, float zMin, float zMax)
        : src_(std::move(src)),
          sBot_((std::max)(0.05f, sBot)),
          sTop_((std::max)(0.05f, sTop)),
          zMin_((std::min)(zMin, zMax)),
          zMax_((std::max)(zMin, zMax))
    {
        const AABB sb = src_->EstimateBounds();
        if (IsValidAabb3(sb))
        {
            const float m = (std::max)(sBot_, sTop_);
            bounds_ = AABB(Vector3f(sb.vMin.x * m, sb.vMin.y * m, sb.vMin.z),
                Vector3f(sb.vMax.x * m, sb.vMax.y * m, sb.vMax.z));
        }
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        const float span = (std::max)(1e-4f, zMax_ - zMin_);
        const float t = std::clamp((p.z - zMin_) / span, 0.0f, 1.0f);
        const float s = sBot_ + (sTop_ - sBot_) * t;
        SdfSample res = src_->Eval(Vector3f(p.x / s, p.y / s, p.z));
        res.dist *= (std::min)(s, 1.0f) * 0.8f;
        return res;
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override
    {
        return src_->Lipschitz() * ((std::max)(sBot_, sTop_) / (std::min)(sBot_, sTop_)) * 1.3f;
    }

private:
    Sdf3DPtr src_;
    float sBot_, sTop_, zMin_, zMax_;
    AABB bounds_;
};

class Displace3DNode final : public Sdf3DNode
{
public:
    Displace3DNode(Sdf3DPtr src, DisplaceNoiseType type, float freq, float amp,
        int octaves, std::uint64_t seed, float stepScale)
        : src_(std::move(src)), type_(type), freq_((std::max)(1e-4f, freq)),
          amp_(amp), octaves_(std::clamp(octaves, 1, 8)), seed_(seed),
          stepScale_(std::clamp(stepScale, 0.1f, 1.0f))
    {
        bounds_ = ExpandAabb3(src_->EstimateBounds(), std::fabs(amp_) + 0.05f);
    }
    SdfSample Eval(const Vector3f& p) const override
    {
        SdfSample s = src_->Eval(p);
        float n = 0.0f;
        switch (type_)
        {
        case DisplaceNoiseType::Fbm:
            n = Fbm3D(p * freq_, octaves_, 2.0f, 0.5f, seed_) * 2.0f - 1.0f;
            break;
        case DisplaceNoiseType::Ridged:
            n = Ridged3D(p * freq_, octaves_, 2.0f, 0.5f, seed_) * 2.0f - 1.0f;
            break;
        case DisplaceNoiseType::Voronoi:
            n = Voronoi3D(p * freq_, 1.0f, false, seed_) * 2.0f - 1.0f;
            break;
        case DisplaceNoiseType::Gyroid:
            n = Gyroid3D(p, freq_, 0.0f);
            break;
        }
        s.dist = (s.dist + n * amp_) * stepScale_;
        return s;
    }
    AABB EstimateBounds() const override { return bounds_; }
    float Lipschitz() const override
    {
        return src_->Lipschitz() + std::fabs(amp_) * freq_ * 1.5f;
    }

private:
    Sdf3DPtr src_;
    DisplaceNoiseType type_;
    float freq_, amp_;
    int octaves_;
    std::uint64_t seed_;
    float stepScale_;
    AABB bounds_;
};

class Material3DNode final : public Sdf3DNode
{
public:
    Material3DNode(Sdf3DPtr src, std::uint16_t matId) : src_(std::move(src)), matId_(matId) {}
    SdfSample Eval(const Vector3f& p) const override
    {
        SdfSample s = src_->Eval(p);
        s.matId = matId_;
        return s;
    }
    AABB EstimateBounds() const override { return src_->EstimateBounds(); }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Sdf3DPtr src_;
    std::uint16_t matId_;
};

} // namespace

Sdf3DPtr MakeSphere3D(float radius) { return std::make_shared<Sphere3DNode>(radius); }
Sdf3DPtr MakeBox3D(const Vector3f& size, float round) { return std::make_shared<Box3DNode>(size, round); }
Sdf3DPtr MakeCylinder3D(float radius, float height, float round) { return std::make_shared<Cylinder3DNode>(radius, height, round); }
Sdf3DPtr MakeCone3D(float radius, float height) { return std::make_shared<CappedCone3DNode>(radius, 0.0f, height); }
Sdf3DPtr MakeCappedCone3D(float radiusBottom, float radiusTop, float height) { return std::make_shared<CappedCone3DNode>(radiusBottom, radiusTop, height); }
Sdf3DPtr MakeTorus3D(float majorRadius, float minorRadius) { return std::make_shared<Torus3DNode>(majorRadius, minorRadius); }
Sdf3DPtr MakeCapsule3D(const Vector3f& a, const Vector3f& b, float radius) { return std::make_shared<Capsule3DNode>(a, b, radius); }
Sdf3DPtr MakeEllipsoid3D(const Vector3f& radii) { return std::make_shared<Ellipsoid3DNode>(radii); }
Sdf3DPtr MakePlane3D(const Vector3f& normal, float offset) { return std::make_shared<Plane3DNode>(normal, offset); }
Sdf3DPtr MakeExtrude2D(Sdf2DPtr profile, float height, float bevel) { return std::make_shared<Extrude2DNode>(std::move(profile), height, bevel); }
Sdf3DPtr MakeLathe2D(Sdf2DPtr profile, float axisOffset, float sweepDeg) { return std::make_shared<Lathe2DNode>(std::move(profile), axisOffset, sweepDeg); }
Sdf3DPtr MakeSweep2D(Sdf2DPtr profile, std::vector<Vector3f> points, bool closed, int subdivisions, float scaleStart, float scaleEnd, float twistDeg, bool capEnds) { return std::make_shared<Sweep2DNode>(std::move(profile), std::move(points), closed, subdivisions, scaleStart, scaleEnd, twistDeg, capEnds); }
Sdf3DPtr MakeLoft2D(std::vector<Sdf2DPtr> profiles, std::vector<float> heights) { return std::make_shared<Loft2DNode>(std::move(profiles), std::move(heights)); }
Sdf3DPtr MakeHeightfield3D(Height2DPtr height, const Vector2f& sizeXY, float baseZ, float scaleZ, float thickness, float stepScale) { return std::make_shared<Heightfield3DNode>(std::move(height), sizeXY, baseZ, scaleZ, thickness, stepScale); }
Sdf3DPtr MakeBool3D(SdfBoolOp op, Sdf3DPtr a, Sdf3DPtr b, float k) { return std::make_shared<Bool3DNode>(op, std::move(a), std::move(b), k); }
Sdf3DPtr MakeTransform3D(Sdf3DPtr source, const Vector3f& translate, const Vector3f& eulerDeg, const Vector3f& scale) { return std::make_shared<Transform3DNode>(std::move(source), translate, eulerDeg, scale); }
Sdf3DPtr MakeRound3D(Sdf3DPtr source, float radius) { return std::make_shared<Round3DNode>(std::move(source), radius); }
Sdf3DPtr MakeShell3D(Sdf3DPtr source, float thickness) { return std::make_shared<Shell3DNode>(std::move(source), thickness); }
Sdf3DPtr MakeMirror3D(Sdf3DPtr source, int axis, float offset) { return std::make_shared<Mirror3DNode>(std::move(source), axis, offset); }
Sdf3DPtr MakeRepeat3D(Sdf3DPtr source, const Vector3f& spacing, const Vector3f& countMin, const Vector3f& countMax) { return std::make_shared<Repeat3DNode>(std::move(source), spacing, countMin, countMax); }
Sdf3DPtr MakePolarRepeat3D(Sdf3DPtr source, int count, int axis, float offsetDeg) { return std::make_shared<PolarRepeat3DNode>(std::move(source), count, axis, offsetDeg); }
Sdf3DPtr MakeBend3D(Sdf3DPtr source, float angleDeg, int axis, int bendAxis) { return std::make_shared<Bend3DNode>(std::move(source), angleDeg, axis, bendAxis); }
Sdf3DPtr MakeTwist3D(Sdf3DPtr source, float rateDegPerMeter, int axis) { return std::make_shared<Twist3DNode>(std::move(source), rateDegPerMeter, axis); }
Sdf3DPtr MakeTaper3D(Sdf3DPtr source, float scaleBottom, float scaleTop, float zMin, float zMax) { return std::make_shared<Taper3DNode>(std::move(source), scaleBottom, scaleTop, zMin, zMax); }
Sdf3DPtr MakeDisplace3D(Sdf3DPtr source, DisplaceNoiseType noiseType, float frequency, float amplitude, int octaves, std::uint64_t seed, float stepScale) { return std::make_shared<Displace3DNode>(std::move(source), noiseType, frequency, amplitude, octaves, seed, stepScale); }
Sdf3DPtr MakeMaterial3D(Sdf3DPtr source, std::uint16_t matId) { return std::make_shared<Material3DNode>(std::move(source), matId); }

} // namespace Aurora::MeshGen
