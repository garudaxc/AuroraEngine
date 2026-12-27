#include "Core/stdheader.h"
#include "Scene/ColliderComponent.h"
#include "Core/Reflection.h"

#include <atomic>

namespace Aurora
{
namespace
{

std::atomic<std::uint64_t> gNextColliderRevision{1};

std::uint64_t AllocateColliderRevision()
{
    return gNextColliderRevision.fetch_add(1, std::memory_order_relaxed);
}

const EnumDesc& GetColliderModeEnum()
{
    static const EnumDesc desc{
        "ColliderMode",
        {
            {"auto", static_cast<std::int64_t>(ColliderMode::Auto)},
            {"none", static_cast<std::int64_t>(ColliderMode::None)},
            {"box", static_cast<std::int64_t>(ColliderMode::Box)},
            {"sphere", static_cast<std::int64_t>(ColliderMode::Sphere)},
            {"capsule", static_cast<std::int64_t>(ColliderMode::Capsule)},
            {"convex_hull", static_cast<std::int64_t>(ColliderMode::ConvexHull)},
            {"mesh", static_cast<std::int64_t>(ColliderMode::Mesh)},
        }
    };
    return desc;
}

} // namespace

ColliderComponent::ColliderComponent()
    : colliderRevision_(AllocateColliderRevision())
{
}

void ColliderComponent::MarkColliderDirty()
{
    colliderRevision_ = AllocateColliderRevision();
    MarkSceneDirty("collider.changed");
}

const TypeDesc& ColliderComponent::StaticTypeDesc()
{
    static const EnumDesc motion{"ColliderMotion", {{"static", 0}, {"kinematic", 1}}};
    static const TypeDesc desc = TypeBuilder<ColliderComponent>(
        "Collider", "Collision shape configuration synchronized to Jolt Physics")
        .Field("enabled", &ColliderComponent::enabled_).Summary().Default(true)
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .EnumField("mode", &ColliderComponent::mode_, &GetColliderModeEnum()).Summary().Default(std::string("auto"))
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .EnumField("motion", &ColliderComponent::motion_, &motion).Summary().Default(std::string("static"))
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .Field("surface_id", &ColliderComponent::surfaceId_).Default(std::string())
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .Field("include_instances", &ColliderComponent::includeInstances_).Summary().Default(true)
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .Field("is_trigger", &ColliderComponent::isTrigger_).Default(false)
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .Field("local_offset", &ColliderComponent::localOffset_).Unit("meters")
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .Field("box_half_extents", &ColliderComponent::boxHalfExtents_).Unit("meters")
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .Field("sphere_radius", &ColliderComponent::sphereRadius_).Range(0.01, 500.0).Unit("meters").Default(0.5f)
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .Field("capsule_radius", &ColliderComponent::capsuleRadius_).Range(0.01, 100.0).Unit("meters").Default(0.35f)
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .Field("capsule_height", &ColliderComponent::capsuleHeight_).Range(0.02, 500.0).Unit("meters").Default(1.8f)
            .OnChanged([](ColliderComponent& c) { c.MarkColliderDirty(); })
        .Build();
    return desc;
}

std::unique_ptr<SceneComponent> ColliderComponent::Clone() const
{
    auto copy = std::make_unique<ColliderComponent>(*this);
    copy->colliderRevision_ = AllocateColliderRevision();
    return copy;
}

} // namespace Aurora
