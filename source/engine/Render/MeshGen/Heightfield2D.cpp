#include "Render/MeshGen/Heightfield2D.h"
#include "Render/MeshGen/SdfNoise.h"

#include <algorithm>
#include <cmath>

namespace Aurora::MeshGen
{
namespace
{

inline float SmoothStep(float e0, float e1, float x)
{
    const float t = std::clamp((x - e0) / (std::max)(1e-6f, e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

class NoiseHeightNode final : public Height2DNode
{
public:
    NoiseHeightNode(float freq, std::uint64_t seed) : freq_((std::max)(1e-4f, freq)), seed_(seed) {}
    float Eval(const Vector2f& xy) const override { return ValueNoise2D(xy * freq_, seed_); }
    float Lipschitz() const override { return freq_ * 1.5f; }

private:
    float freq_;
    std::uint64_t seed_;
};

class FbmHeightNode final : public Height2DNode
{
public:
    FbmHeightNode(float freq, int octaves, float lac, float gain, std::uint64_t seed)
        : freq_((std::max)(1e-4f, freq)), oct_(std::clamp(octaves, 1, 10)),
          lac_((std::max)(1.01f, lac)), gain_(std::clamp(gain, 0.05f, 0.99f)), seed_(seed)
    {
    }
    float Eval(const Vector2f& xy) const override { return Fbm2D(xy * freq_, oct_, lac_, gain_, seed_); }
    float Lipschitz() const override { return freq_ * 2.5f; }

private:
    float freq_;
    int oct_;
    float lac_, gain_;
    std::uint64_t seed_;
};

class RidgedHeightNode final : public Height2DNode
{
public:
    RidgedHeightNode(float freq, int octaves, float lac, float gain, std::uint64_t seed)
        : freq_((std::max)(1e-4f, freq)), oct_(std::clamp(octaves, 1, 10)),
          lac_((std::max)(1.01f, lac)), gain_(std::clamp(gain, 0.05f, 0.99f)), seed_(seed)
    {
    }
    float Eval(const Vector2f& xy) const override { return Ridged2D(xy * freq_, oct_, lac_, gain_, seed_); }
    float Lipschitz() const override { return freq_ * 3.0f; }

private:
    float freq_;
    int oct_;
    float lac_, gain_;
    std::uint64_t seed_;
};

class VoronoiHeightNode final : public Height2DNode
{
public:
    VoronoiHeightNode(float freq, float jitter, bool edges, std::uint64_t seed)
        : freq_((std::max)(1e-4f, freq)), jitter_(jitter), edges_(edges), seed_(seed)
    {
    }
    float Eval(const Vector2f& xy) const override { return Voronoi2D(xy * freq_, jitter_, edges_, seed_); }
    float Lipschitz() const override { return freq_ * 2.0f; }

private:
    float freq_, jitter_;
    bool edges_;
    std::uint64_t seed_;
};

class RampHeightNode final : public Height2DNode
{
public:
    RampHeightNode(const Vector2f& dir, float start, float end, float low, float high)
        : start_(start), end_(end), low_(low), high_(high)
    {
        const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
        dir_ = len > 1e-6f ? (dir / len) : Vector2f(1.0f, 0.0f);
    }
    float Eval(const Vector2f& xy) const override
    {
        const float proj = xy.x * dir_.x + xy.y * dir_.y;
        const float denom = end_ - start_;
        const float t = std::fabs(denom) > 1e-6f ? std::clamp((proj - start_) / denom, 0.0f, 1.0f) : 0.0f;
        return low_ + (high_ - low_) * t;
    }
    float MinVal() const override { return (std::min)(low_, high_); }
    float MaxVal() const override { return (std::max)(low_, high_); }
    float Lipschitz() const override
    {
        return std::fabs(high_ - low_) / (std::max)(1e-4f, std::fabs(end_ - start_));
    }

private:
    Vector2f dir_;
    float start_, end_, low_, high_;
};

class RadialHeightNode final : public Height2DNode
{
public:
    RadialHeightNode(const Vector2f& center, float radius, float peak, float falloff)
        : center_(center), radius_((std::max)(1e-4f, radius)), peak_(peak), falloff_((std::max)(0.1f, falloff))
    {
    }
    float Eval(const Vector2f& xy) const override
    {
        const Vector2f d = xy - center_;
        const float r = std::sqrt(d.x * d.x + d.y * d.y) / radius_;
        if (r >= 1.0f)
            return 0.0f;
        return peak_ * std::pow(1.0f - r, falloff_);
    }
    float MinVal() const override { return (std::min)(0.0f, peak_); }
    float MaxVal() const override { return (std::max)(0.0f, peak_); }
    float Lipschitz() const override { return std::fabs(peak_) * falloff_ / radius_; }

private:
    Vector2f center_;
    float radius_, peak_, falloff_;
};

class Sdf2DHeightNode final : public Height2DNode
{
public:
    Sdf2DHeightNode(Sdf2DPtr profile, float height, float bevel, bool invert)
        : profile_(std::move(profile)), height_(height), bevel_((std::max)(1e-4f, bevel)), invert_(invert)
    {
    }
    float Eval(const Vector2f& xy) const override
    {
        const float d = profile_->Eval(xy);
        const float t = invert_ ? SmoothStep(-bevel_, bevel_, d) : (1.0f - SmoothStep(-bevel_, bevel_, d));
        return height_ * t;
    }
    float MinVal() const override { return (std::min)(0.0f, height_); }
    float MaxVal() const override { return (std::max)(0.0f, height_); }
    float Lipschitz() const override { return std::fabs(height_) / bevel_; }

private:
    Sdf2DPtr profile_;
    float height_, bevel_;
    bool invert_;
};

class WarpHeightNode final : public Height2DNode
{
public:
    WarpHeightNode(Height2DPtr src, Height2DPtr fx, Height2DPtr fy, float strength)
        : src_(std::move(src)), fx_(std::move(fx)), fy_(std::move(fy)), strength_(strength)
    {
    }
    float Eval(const Vector2f& xy) const override
    {
        const float dx = (fx_->Eval(xy) - 0.5f) * strength_;
        const float dy = fy_ ? (fy_->Eval(xy) - 0.5f) * strength_ : dx;
        return src_->Eval(Vector2f(xy.x + dx, xy.y + dy));
    }
    float MinVal() const override { return src_->MinVal(); }
    float MaxVal() const override { return src_->MaxVal(); }
    float Lipschitz() const override { return src_->Lipschitz() * (1.0f + std::fabs(strength_)); }

private:
    Height2DPtr src_, fx_, fy_;
    float strength_;
};

class TerraceHeightNode final : public Height2DNode
{
public:
    TerraceHeightNode(Height2DPtr src, int steps, float smoothness)
        : src_(std::move(src)), steps_(std::clamp(steps, 2, 64)), smooth_(std::clamp(smoothness, 0.0f, 0.49f))
    {
    }
    float Eval(const Vector2f& xy) const override
    {
        const float v = src_->Eval(xy);
        const float s = v * static_cast<float>(steps_);
        const float base = std::floor(s);
        const float f = s - base;
        float t = 0.0f;
        if (smooth_ > 1e-4f)
            t = SmoothStep(0.5f - smooth_, 0.5f + smooth_, f);
        else
            t = f >= 0.5f ? 1.0f : 0.0f;
        return (base + t) / static_cast<float>(steps_);
    }
    float MinVal() const override { return src_->MinVal(); }
    float MaxVal() const override { return src_->MaxVal(); }
    float Lipschitz() const override { return src_->Lipschitz() * 2.0f; }

private:
    Height2DPtr src_;
    int steps_;
    float smooth_;
};

class ClampHeightNode final : public Height2DNode
{
public:
    ClampHeightNode(Height2DPtr src, float lo, float hi)
        : src_(std::move(src)), lo_((std::min)(lo, hi)), hi_((std::max)(lo, hi))
    {
    }
    float Eval(const Vector2f& xy) const override { return std::clamp(src_->Eval(xy), lo_, hi_); }
    float MinVal() const override { return lo_; }
    float MaxVal() const override { return hi_; }
    float Lipschitz() const override { return src_->Lipschitz(); }

private:
    Height2DPtr src_;
    float lo_, hi_;
};

class RemapHeightNode final : public Height2DNode
{
public:
    RemapHeightNode(Height2DPtr src, float inMin, float inMax, float outMin, float outMax, float exp)
        : src_(std::move(src)), inMin_(inMin), inMax_(inMax), outMin_(outMin), outMax_(outMax),
          exp_(std::clamp(exp, 0.05f, 16.0f))
    {
    }
    float Eval(const Vector2f& xy) const override
    {
        const float v = src_->Eval(xy);
        const float denom = inMax_ - inMin_;
        const float t = std::fabs(denom) > 1e-6f ? std::clamp((v - inMin_) / denom, 0.0f, 1.0f) : 0.0f;
        return outMin_ + (outMax_ - outMin_) * std::pow(t, exp_);
    }
    float MinVal() const override { return (std::min)(outMin_, outMax_); }
    float MaxVal() const override { return (std::max)(outMin_, outMax_); }
    float Lipschitz() const override
    {
        return src_->Lipschitz() * std::fabs(outMax_ - outMin_) / (std::max)(1e-4f, std::fabs(inMax_ - inMin_));
    }

private:
    Height2DPtr src_;
    float inMin_, inMax_, outMin_, outMax_, exp_;
};

class BlendHeightNode final : public Height2DNode
{
public:
    BlendHeightNode(Height2DPtr a, Height2DPtr b, HeightBlendOp mode, float weight)
        : a_(std::move(a)), b_(std::move(b)), mode_(mode), w_(weight)
    {
    }
    float Eval(const Vector2f& xy) const override
    {
        const float va = a_->Eval(xy);
        const float vb = b_->Eval(xy);
        switch (mode_)
        {
        case HeightBlendOp::Add: return va + vb * w_;
        case HeightBlendOp::Multiply: return va * (1.0f - w_ + vb * w_);
        case HeightBlendOp::Max: return (std::max)(va, vb);
        case HeightBlendOp::Min: return (std::min)(va, vb);
        case HeightBlendOp::Mix: return va + (vb - va) * std::clamp(w_, 0.0f, 1.0f);
        }
        return va;
    }
    float MinVal() const override
    {
        const float amin = a_->MinVal(), bmin = b_->MinVal();
        switch (mode_)
        {
        case HeightBlendOp::Add: return amin + (w_ >= 0.0f ? bmin * w_ : b_->MaxVal() * w_);
        case HeightBlendOp::Multiply: return (std::min)(amin, amin * bmin);
        case HeightBlendOp::Max: return (std::max)(amin, bmin);
        case HeightBlendOp::Min: return (std::min)(amin, bmin);
        case HeightBlendOp::Mix: return (std::min)(amin, bmin);
        }
        return amin;
    }
    float MaxVal() const override
    {
        const float amax = a_->MaxVal(), bmax = b_->MaxVal();
        switch (mode_)
        {
        case HeightBlendOp::Add: return amax + (w_ >= 0.0f ? bmax * w_ : b_->MinVal() * w_);
        case HeightBlendOp::Multiply: return (std::max)(amax, amax * bmax);
        case HeightBlendOp::Max: return (std::max)(amax, bmax);
        case HeightBlendOp::Min: return (std::min)(amax, bmax);
        case HeightBlendOp::Mix: return (std::max)(amax, bmax);
        }
        return amax;
    }
    float Lipschitz() const override { return a_->Lipschitz() + b_->Lipschitz() * std::fabs(w_); }

private:
    Height2DPtr a_, b_;
    HeightBlendOp mode_;
    float w_;
};

} // namespace

Height2DPtr MakeNoiseHeight(float frequency, std::uint64_t seed) { return std::make_shared<NoiseHeightNode>(frequency, seed); }
Height2DPtr MakeFbmHeight(float frequency, int octaves, float lacunarity, float gain, std::uint64_t seed) { return std::make_shared<FbmHeightNode>(frequency, octaves, lacunarity, gain, seed); }
Height2DPtr MakeRidgedHeight(float frequency, int octaves, float lacunarity, float gain, std::uint64_t seed) { return std::make_shared<RidgedHeightNode>(frequency, octaves, lacunarity, gain, seed); }
Height2DPtr MakeVoronoiHeight(float frequency, float jitter, bool edges, std::uint64_t seed) { return std::make_shared<VoronoiHeightNode>(frequency, jitter, edges, seed); }
Height2DPtr MakeRampHeight(const Vector2f& direction, float start, float end, float low, float high) { return std::make_shared<RampHeightNode>(direction, start, end, low, high); }
Height2DPtr MakeRadialHeight(const Vector2f& center, float radius, float peak, float falloff) { return std::make_shared<RadialHeightNode>(center, radius, peak, falloff); }
Height2DPtr MakeSdf2DHeight(Sdf2DPtr profile, float height, float bevel, bool invert) { return std::make_shared<Sdf2DHeightNode>(std::move(profile), height, bevel, invert); }
Height2DPtr MakeWarpHeight(Height2DPtr source, Height2DPtr fieldX, Height2DPtr fieldY, float strength) { return std::make_shared<WarpHeightNode>(std::move(source), std::move(fieldX), std::move(fieldY), strength); }
Height2DPtr MakeTerraceHeight(Height2DPtr source, int steps, float smoothness) { return std::make_shared<TerraceHeightNode>(std::move(source), steps, smoothness); }
Height2DPtr MakeClampHeight(Height2DPtr source, float minVal, float maxVal) { return std::make_shared<ClampHeightNode>(std::move(source), minVal, maxVal); }
Height2DPtr MakeRemapHeight(Height2DPtr source, float inMin, float inMax, float outMin, float outMax, float exponent) { return std::make_shared<RemapHeightNode>(std::move(source), inMin, inMax, outMin, outMax, exponent); }
Height2DPtr MakeBlendHeight(Height2DPtr a, Height2DPtr b, HeightBlendOp mode, float weight) { return std::make_shared<BlendHeightNode>(std::move(a), std::move(b), mode, weight); }

bool BuildHeightfieldMesh(const Height2DNode& height,
    const Vector2f& sizeXY,
    std::uint32_t resX,
    std::uint32_t resY,
    float baseZ,
    float scaleZ,
    bool solidBottom,
    float bottomZ,
    const std::string& materialSlot,
    float uvWorldScale,
    const MeshEvalBudget& budget,
    RawTriangleMesh& outMesh,
    std::string& error)
{
    outMesh.Clear();
    if (resX < 2 || resY < 2 || resX > budget.maxHeightfieldAxis || resY > budget.maxHeightfieldAxis)
    {
        error = "BuildHeightfieldMesh: resolution out of budget [2, maxHeightfieldAxis].";
        return false;
    }
    const float sx = (std::max)(0.01f, sizeXY.x);
    const float sy = (std::max)(0.01f, sizeXY.y);
    const float uvScale = (std::max)(1e-4f, uvWorldScale);
    const std::uint64_t topVerts = static_cast<std::uint64_t>(resX + 1) * (resY + 1);
    const std::uint64_t estTris = static_cast<std::uint64_t>(resX) * resY * 2 +
        (solidBottom ? static_cast<std::uint64_t>(resX + resY) * 4 + 2 : 0);
    if (topVerts > budget.maxVertices || estTris > budget.maxTriangles)
    {
        error = "BuildHeightfieldMesh: grid exceeds vertex/triangle budget.";
        return false;
    }

    const std::uint16_t matId = outMesh.materials.Intern(materialSlot);
    const float dx = sx / static_cast<float>(resX);
    const float dy = sy / static_cast<float>(resY);
    const float hx = sx * 0.5f;
    const float hy = sy * 0.5f;

    std::vector<float> zGrid(static_cast<std::size_t>(topVerts), baseZ);
    auto idx = [&](std::uint32_t x, std::uint32_t y) { return static_cast<std::size_t>(y) * (resX + 1) + x; };
    for (std::uint32_t y = 0; y <= resY; ++y)
    {
        const float py = -hy + static_cast<float>(y) * dy;
        for (std::uint32_t x = 0; x <= resX; ++x)
        {
            const float px = -hx + static_cast<float>(x) * dx;
            zGrid[idx(x, y)] = baseZ + scaleZ * ClampFinite(height.Eval(Vector2f(px, py)));
        }
    }

    outMesh.positions.reserve(static_cast<std::size_t>(topVerts) + (solidBottom ? (resX + resY + 4) * 4 : 0));
    outMesh.normals.reserve(outMesh.positions.capacity());
    outMesh.uvs.reserve(outMesh.positions.capacity());
    outMesh.triangles.reserve(static_cast<std::size_t>(estTris));

    for (std::uint32_t y = 0; y <= resY; ++y)
    {
        const float py = -hy + static_cast<float>(y) * dy;
        for (std::uint32_t x = 0; x <= resX; ++x)
        {
            const float px = -hx + static_cast<float>(x) * dx;
            const float z = zGrid[idx(x, y)];
            const float zL = zGrid[idx(x > 0 ? x - 1 : x, y)];
            const float zR = zGrid[idx(x < resX ? x + 1 : x, y)];
            const float zD = zGrid[idx(x, y > 0 ? y - 1 : y)];
            const float zU = zGrid[idx(x, y < resY ? y + 1 : y)];
            const float spanX = (x > 0 && x < resX ? 2.0f : 1.0f) * dx;
            const float spanY = (y > 0 && y < resY ? 2.0f : 1.0f) * dy;
            Vector3f n(-(zR - zL) / spanX, -(zU - zD) / spanY, 1.0f);
            n.Normalize();
            outMesh.positions.push_back(Vector3f(px, py, z));
            outMesh.normals.push_back(n);
            outMesh.uvs.push_back(Vector2f((px + hx) / uvScale, (py + hy) / uvScale));
        }
    }

    for (std::uint32_t y = 0; y < resY; ++y)
    {
        for (std::uint32_t x = 0; x < resX; ++x)
        {
            const auto a = static_cast<std::uint32_t>(idx(x, y));
            const auto b = a + 1;
            const auto c = a + (resX + 1) + 1;
            const auto d = a + (resX + 1);
            outMesh.triangles.push_back({{a, b, c}, matId});
            outMesh.triangles.push_back({{a, c, d}, matId});
        }
    }

    if (solidBottom)
    {
        auto addSkirtEdge = [&](std::uint32_t count, auto samplePos, const Vector3f& nrm) {
            const auto base = static_cast<std::uint32_t>(outMesh.positions.size());
            float u = 0.0f;
            Vector3f prev = samplePos(0);
            for (std::uint32_t i = 0; i <= count; ++i)
            {
                const Vector3f p = samplePos(i);
                if (i > 0)
                    u += std::hypot(p.x - prev.x, p.y - prev.y) / uvScale;
                prev = p;
                const float hSpan = (p.z - bottomZ) / uvScale;
                outMesh.positions.push_back(Vector3f(p.x, p.y, bottomZ));
                outMesh.normals.push_back(nrm);
                outMesh.uvs.push_back(Vector2f(u, 0.0f));
                outMesh.positions.push_back(p);
                outMesh.normals.push_back(nrm);
                outMesh.uvs.push_back(Vector2f(u, hSpan));
            }
            for (std::uint32_t i = 0; i < count; ++i)
            {
                const std::uint32_t a = base + i * 2;
                outMesh.triangles.push_back({{a, a + 2, a + 3}, matId});
                outMesh.triangles.push_back({{a, a + 3, a + 1}, matId});
            }
        };

        addSkirtEdge(resX, [&](std::uint32_t i) {
            return Vector3f(-hx + i * dx, -hy, zGrid[idx(i, 0)]);
        }, -Vector3f::UNIT_Y);
        addSkirtEdge(resY, [&](std::uint32_t i) {
            return Vector3f(hx, -hy + i * dy, zGrid[idx(resX, i)]);
        }, Vector3f::UNIT_X);
        addSkirtEdge(resX, [&](std::uint32_t i) {
            const std::uint32_t rx = resX - i;
            return Vector3f(-hx + rx * dx, hy, zGrid[idx(rx, resY)]);
        }, Vector3f::UNIT_Y);
        addSkirtEdge(resY, [&](std::uint32_t i) {
            const std::uint32_t ry = resY - i;
            return Vector3f(-hx, -hy + ry * dy, zGrid[idx(0, ry)]);
        }, -Vector3f::UNIT_X);

        // Bottom cap (-Z)
        const auto bot = static_cast<std::uint32_t>(outMesh.positions.size());
        outMesh.positions.push_back(Vector3f(-hx, -hy, bottomZ));
        outMesh.positions.push_back(Vector3f( hx, -hy, bottomZ));
        outMesh.positions.push_back(Vector3f( hx,  hy, bottomZ));
        outMesh.positions.push_back(Vector3f(-hx,  hy, bottomZ));
        for (int k = 0; k < 4; ++k)
            outMesh.normals.push_back(-Vector3f::UNIT_Z);
        outMesh.uvs.push_back(Vector2f(0.0f, 0.0f));
        outMesh.uvs.push_back(Vector2f(sx / uvScale, 0.0f));
        outMesh.uvs.push_back(Vector2f(sx / uvScale, sy / uvScale));
        outMesh.uvs.push_back(Vector2f(0.0f, sy / uvScale));
        outMesh.triangles.push_back({{bot + 0, bot + 2, bot + 1}, matId});
        outMesh.triangles.push_back({{bot + 0, bot + 3, bot + 2}, matId});
    }
    return true;
}

} // namespace Aurora::MeshGen
