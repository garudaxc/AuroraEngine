#include "Scene/Transform.h"
#include "Core/Reflection.h"

#include <cmath>

namespace Aurora
{
namespace
{

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;

Vector3f SafeNormalize(const Vector3f& v, const Vector3f& fallback)
{
    const float lenSq = v.LengthSQ();
    if (lenSq > 1e-10f && std::isfinite(lenSq))
        return v * (1.0f / std::sqrt(lenSq));
    return fallback;
}

float SafeRecip(float s)
{
    return (std::abs(s) > 1e-6f && std::isfinite(s)) ? (1.0f / s) : 0.0f;
}

Quaternionf NormalizedQuat(const Quaternionf& q)
{
    Quaternionf out = q;
    const float lenSq = out.LengthSQ();
    if (lenSq > 1e-10f && std::isfinite(lenSq))
        out.Normalize();
    else
        out = Quaternionf::IDENTITY;
    return out;
}

} // namespace

void Transform::SetTranslation(const Vector3f& vTrans)
{
    Position_ = vTrans;
}

void Transform::SetRotation(const Quaternionf& qRot)
{
    Rotation_ = NormalizedQuat(qRot);
}

void Transform::SetScale(const Vector3f& vScale)
{
    Scale_ = vScale;
}

void Transform::SetEulerDegrees(const Vector3f& eulerDeg)
{
    // Intrinsic ZYX order (yaw around Z, then pitch around X, then roll around Y) or XYZ:
    // Compose as q = qZ * qY * qX (standard Z-up world yaw/pitch/roll).
    const float rx = eulerDeg.x * kDegToRad;
    const float ry = eulerDeg.y * kDegToRad;
    const float rz = eulerDeg.z * kDegToRad;

    const Quaternionf qx(Vector3f::UNIT_X, rx);
    const Quaternionf qy(Vector3f::UNIT_Y, ry);
    const Quaternionf qz(Vector3f::UNIT_Z, rz);

    Quaternionf qzy;
    QuaternionMultiply(qzy, qz, qy);
    Quaternionf q;
    QuaternionMultiply(q, qzy, qx);
    Rotation_ = NormalizedQuat(q);
}

Vector3f Transform::GetEulerDegrees() const
{
    // Matches q = qZ(yaw) * qY(roll) * qX(pitch) decomposition using basis vectors.
    const Quaternionf q = NormalizedQuat(Rotation_);
    const float sinrCosp = 2.0f * (q.w * q.x + q.y * q.z);
    const float cosrCosp = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
    const float rx = std::atan2(sinrCosp, cosrCosp);

    const float sinp = 2.0f * (q.w * q.y - q.z * q.x);
    float ry = 0.0f;
    if (std::abs(sinp) >= 1.0f)
        ry = std::copysign(Mathf::HALF_PI, sinp);
    else
        ry = std::asin(sinp);

    const float sinyCosp = 2.0f * (q.w * q.z + q.x * q.y);
    const float cosyCosp = 1.0f - 2.0f * (q.y * q.y + q.z * q.z);
    const float rz = std::atan2(sinyCosp, cosyCosp);

    return Vector3f(rx * kRadToDeg, ry * kRadToDeg, rz * kRadToDeg);
}

void Transform::Rotate(const Quaternionf& qRot)
{
    QuaternionMultiply(Rotation_, qRot, Rotation_);
    Rotation_ = NormalizedQuat(Rotation_);
}

void Transform::Translate(const Vector3f& vDis)
{
    Position_ += vDis;
}

Matrix4f Transform::GetMatrix() const
{
    // Row-vector convention: v' = v * (S * R * T).
    Matrix4f rot;
    MatrixFromQuaternion(rot, NormalizedQuat(Rotation_));

    rot._11 *= Scale_.x;
    rot._12 *= Scale_.x;
    rot._13 *= Scale_.x;
    rot._14 = 0.0f;

    rot._21 *= Scale_.y;
    rot._22 *= Scale_.y;
    rot._23 *= Scale_.y;
    rot._24 = 0.0f;

    rot._31 *= Scale_.z;
    rot._32 *= Scale_.z;
    rot._33 *= Scale_.z;
    rot._34 = 0.0f;

    rot._41 = Position_.x;
    rot._42 = Position_.y;
    rot._43 = Position_.z;
    rot._44 = 1.0f;
    return rot;
}

Matrix4f Transform::GetNormalMatrix() const
{
    const Matrix4f m = GetMatrix();
    const Matrix3f linear(
        m._11, m._12, m._13,
        m._21, m._22, m._23,
        m._31, m._32, m._33);
    Matrix3f invLinear;
    MatrixInverse(invLinear, linear);
    invLinear.TransposeSelf();
    return Matrix4f(
        invLinear._11, invLinear._12, invLinear._13, 0.0f,
        invLinear._21, invLinear._22, invLinear._23, 0.0f,
        invLinear._31, invLinear._32, invLinear._33, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
}

Transform Transform::FromMatrix(const Matrix4f& m)
{
    Transform out;
    out.Position_.Set(m._41, m._42, m._43);

    Vector3f rowX(m._11, m._12, m._13);
    Vector3f rowY(m._21, m._22, m._23);
    Vector3f rowZ(m._31, m._32, m._33);

    const float sx = rowX.Length();
    const float sy = rowY.Length();
    const float sz = rowZ.Length();
    out.Scale_.Set(sx, sy, sz);

    rowX = (sx > 1e-6f) ? (rowX / sx) : Vector3f::UNIT_X;
    rowY = (sy > 1e-6f) ? (rowY / sy) : Vector3f::UNIT_Y;
    rowZ = (sz > 1e-6f) ? (rowZ / sz) : Vector3f::UNIT_Z;

    // Handle negative determinant (reflection) by flipping X axis.
    const float det = rowX.Dot(rowY.Cross(rowZ));
    if (det < 0.0f)
    {
        out.Scale_.x = -out.Scale_.x;
        rowX = -rowX;
    }

    Matrix4f rot(
        rowX.x, rowX.y, rowX.z, 0.0f,
        rowY.x, rowY.y, rowY.z, 0.0f,
        rowZ.x, rowZ.y, rowZ.z, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
    QuaternionFromRotationMatrix(out.Rotation_, rot);
    out.Rotation_ = NormalizedQuat(out.Rotation_);
    return out;
}

void Transform::LookAt(const Vector3f& eye, const Vector3f& target, const Vector3f& worldUp)
{
    Position_ = eye;

    const Vector3f forward = SafeNormalize(target - eye, Vector3f::UNIT_Y);
    Vector3f upHint = SafeNormalize(worldUp, Vector3f::UNIT_Z);
    Vector3f right = forward.Cross(upHint);
    if (right.LengthSQ() < 1e-8f)
    {
        // Forward is nearly parallel to worldUp; choose a stable orthogonal hint.
        const Vector3f fallbackHint = (std::abs(forward.x) < 0.9f) ? Vector3f::UNIT_X : Vector3f::UNIT_Y;
        right = forward.Cross(fallbackHint);
    }
    right.Normalize();
    const Vector3f up = SafeNormalize(right.Cross(forward), Vector3f::UNIT_Z);

    // Row-vector basis: row0 = right (+X), row1 = forward (+Y), row2 = up (+Z).
    Matrix4f rot(
        right.x, right.y, right.z, 0.0f,
        forward.x, forward.y, forward.z, 0.0f,
        up.x, up.y, up.z, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f);
    QuaternionFromRotationMatrix(Rotation_, rot);
    Rotation_ = NormalizedQuat(Rotation_);
}

Vector3f Transform::TransformPoint(const Vector3f& p) const
{
    const Vector3f scaled(p.x * Scale_.x, p.y * Scale_.y, p.z * Scale_.z);
    return Rotation_.Transform(scaled) + Position_;
}

Vector3f Transform::TransformDirection(const Vector3f& d) const
{
    return Rotation_.Transform(d);
}

Vector3f Transform::UpDir() const
{
    return Rotation_.Transform(Vector3f::UNIT_Z);
}

Vector3f Transform::ForwardDir() const
{
    return Rotation_.Transform(Vector3f::UNIT_Y);
}

Vector3f Transform::RightDir() const
{
    return Rotation_.Transform(Vector3f::UNIT_X);
}

// Note: exact only for uniform scale; for non-uniform scale combined with rotation,
// use the inverse of GetMatrix().
Transform Transform::Inverse() const
{
    Transform inv;
    inv.Rotation_ = NormalizedQuat(Rotation_).Inverse();
    inv.Scale_.Set(SafeRecip(Scale_.x), SafeRecip(Scale_.y), SafeRecip(Scale_.z));
    const Vector3f unrotated = inv.Rotation_.Transform(-Position_);
    inv.Position_.Set(unrotated.x * inv.Scale_.x, unrotated.y * inv.Scale_.y, unrotated.z * inv.Scale_.z);
    return inv;
}

const Transform& Transform::InverseSelf()
{
    *this = Inverse();
    return *this;
}

const TypeDesc& Transform::StaticTypeDesc()
{
    static const TypeDesc desc = TypeBuilder<Transform>("Transform", "Local 3D SRT transform (right-handed Z-up)")
        .Property<Vector3f>("position",
            [](const Transform& t) { return t.GetTranslation(); },
            [](Transform& t, const Vector3f& v, std::string&) { t.SetTranslation(v); return true; })
            .Summary().Unit("meters").Default(Vector3f::ZERO)
        .Property<Vector3f>("rotation_euler_deg",
            [](const Transform& t) { return t.GetEulerDegrees(); },
            [](Transform& t, const Vector3f& v, std::string&) { t.SetEulerDegrees(v); return true; })
            .Summary().Unit("degrees").Default(Vector3f::ZERO)
        .Property<Quaternionf>("rotation_quat",
            [](const Transform& t) { return t.GetRotation(); },
            [](Transform& t, const Quaternionf& q, std::string&) { t.SetRotation(q); return true; })
            .Help("Rotation quaternion [w, x, y, z]")
        .Property<Vector3f>("scale",
            [](const Transform& t) { return t.GetScale(); },
            [](Transform& t, const Vector3f& s, std::string&) { t.SetScale(s); return true; })
            .Summary().Default(Vector3f::ONE)
        .Build();
    return desc;
}

} // namespace Aurora
