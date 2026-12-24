#pragma once

#include "Core/stdheader.h"

namespace Aurora
{

struct TypeDesc;

class Transform
{
public:
    void LookAt(const Vector3f& eye, const Vector3f& target, const Vector3f& worldUp = Vector3f::UNIT_Z);

    void SetTranslation(const Vector3f& vTrans);
    void SetRotation(const Quaternionf& qRot);
    void SetScale(const Vector3f& vScale);
    void SetEulerDegrees(const Vector3f& eulerDeg);

    void Rotate(const Quaternionf& qRot);
    void Translate(const Vector3f& vDis);

    const Vector3f& GetScale() const { return Scale_; }
    const Quaternionf& GetRotation() const { return Rotation_; }
    const Vector3f& GetTranslation() const { return Position_; }
    Vector3f GetEulerDegrees() const;

    // Row-vector convention: M = S * R * T, translation in row 4 (_41, _42, _43).
    Matrix4f GetMatrix() const;
    // Upper-left 3x3 inverse-transpose packed into a 4x4 matrix (for transforming normals).
    Matrix4f GetNormalMatrix() const;
    static Transform FromMatrix(const Matrix4f& m);

    Vector3f TransformPoint(const Vector3f& p) const;
    Vector3f TransformDirection(const Vector3f& d) const;

    Vector3f UpDir() const;
    Vector3f ForwardDir() const;
    Vector3f RightDir() const;

    Transform Inverse() const;
    const Transform& InverseSelf();

    static const TypeDesc& StaticTypeDesc();

private:
    Vector3f Position_{0.0f, 0.0f, 0.0f};
    Quaternionf Rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    Vector3f Scale_{1.0f, 1.0f, 1.0f};
};

} // namespace Aurora
