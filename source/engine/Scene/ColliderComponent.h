#pragma once

#include "Math/Vector.h"
#include "Scene/SceneComponent.h"

#include <cstdint>

namespace Aurora
{

enum class ColliderMode : std::uint8_t
{
    Auto = 0,
    None = 1,
    Box = 2,
    Sphere = 3,
    Capsule = 4,
    ConvexHull = 5,
    Mesh = 6,
};

enum class ColliderMotion : std::uint8_t { Static, Kinematic };

class ColliderComponent final : public SceneComponent
{
public:
    ColliderComponent();

    const TypeDesc& GetTypeDesc() const override { return StaticTypeDesc(); }
    void* ReflectedPtr() override { return this; }
    const void* ReflectedPtr() const override { return this; }
    static const TypeDesc& StaticTypeDesc();
    std::unique_ptr<SceneComponent> Clone() const override;

    ColliderMotion motion_ = ColliderMotion::Static;
    std::string surfaceId_;
    ColliderMode mode_ = ColliderMode::Auto;
    bool includeInstances_ = true;
    bool isTrigger_ = false;
    Vector3f localOffset_ = Vector3f::ZERO;
    Vector3f boxHalfExtents_{0.5f, 0.5f, 0.5f};
    float sphereRadius_ = 0.5f;
    float capsuleRadius_ = 0.35f;
    float capsuleHeight_ = 1.8f;

    mutable std::uint64_t colliderRevision_ = 1;

    void MarkColliderDirty();
};

} // namespace Aurora
