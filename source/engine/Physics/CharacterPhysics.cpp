#include "Core/stdheader.h"
#include "Physics/CharacterPhysics.h"
#include "Physics/JoltTypeRegistry.h"

#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>

#include <algorithm>
#include <cmath>

namespace Aurora
{
namespace
{

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;

} // namespace

CharacterPhysics::CharacterPhysics() = default;

CharacterPhysics::~CharacterPhysics()
{
    Shutdown();
}

JPH::ShapeRefC CharacterPhysics::BuildCapsuleShape(const CharacterPhysicsConfig& cfg) const
{
    const float radius = std::clamp(cfg.capsuleRadius, 0.08f, 2.0f);
    const float totalHeight = (std::max)(radius * 2.0f + 0.04f, cfg.capsuleHeight);
    const float halfCyl = (std::max)(0.01f, totalHeight * 0.5f - radius);

    JPH::CapsuleShapeSettings capSettings(halfCyl, radius);
    const auto capRes = capSettings.Create();
    if (!capRes.IsValid())
        return nullptr;

    // Place capsule bottom at local (0, 0, 0) as required by JPH::CharacterBaseSettings.
    JPH::RotatedTranslatedShapeSettings rtSettings(
        JPH::Vec3(0.0f, halfCyl + radius, 0.0f),
        JPH::Quat::sIdentity(),
        capRes.Get().GetPtr());
    const auto rtRes = rtSettings.Create();
    return rtRes.IsValid() ? rtRes.Get() : nullptr;
}

bool CharacterPhysics::Initialize(PhysicsWorld& world,
    const CharacterPhysicsConfig& config,
    const Vector3f& initialPosition)
{
    Shutdown();
    if (!world.IsInitialized() || !world.NativeSystem() || !world.TempAllocator())
        return false;

    EnsureAuroraPhysicsInitialized();
    config_ = config;
    const JPH::ShapeRefC shape = BuildCapsuleShape(config_);
    if (!shape)
        return false;

    JPH::CharacterVirtualSettings settings;
    settings.mUp = JPH::Vec3::sAxisY();
    settings.mShape = shape;
    // Accept ground support contacts only on the bottom hemisphere so walls do not register as ground.
    const float radius = std::clamp(config_.capsuleRadius, 0.08f, 2.0f);
    settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -radius);
    settings.mMaxSlopeAngle = std::clamp(config_.maxSlopeDeg, 5.0f, 89.0f) * kDegToRad;
    settings.mCharacterPadding = std::clamp(config_.characterPadding, 0.005f, 0.1f);
    settings.mPredictiveContactDistance = std::clamp(config_.predictiveContactDistance, 0.02f, 0.5f);
    settings.mEnhancedInternalEdgeRemoval = true;
    settings.mPenetrationRecoverySpeed = 1.0f;
    settings.mBackFaceMode = JPH::EBackFaceMode::IgnoreBackFaces;

    world_ = &world;
    character_ = new JPH::CharacterVirtual(
        &settings,
        ToJoltRVec3(initialPosition),
        JPH::Quat::sIdentity(),
        0u,
        world_->NativeSystem());

    SetState(initialPosition, Vector3f::ZERO);
    return character_ != nullptr;
}

void CharacterPhysics::Shutdown()
{
    character_ = nullptr;
    world_ = nullptr;
    state_ = {};
}

void CharacterPhysics::ApplyConfig(const CharacterPhysicsConfig& config)
{
    const bool shapeChanged =
        std::abs(config.capsuleRadius - config_.capsuleRadius) > 1e-4f ||
        std::abs(config.capsuleHeight - config_.capsuleHeight) > 1e-4f;
    config_ = config;

    if (!IsInitialized())
        return;

    character_->SetMaxSlopeAngle(std::clamp(config_.maxSlopeDeg, 5.0f, 89.0f) * kDegToRad);

    if (shapeChanged)
    {
        const JPH::ShapeRefC nextShape = BuildCapsuleShape(config_);
        if (nextShape)
        {
            const auto bpFilter = world_->NativeSystem()->GetDefaultBroadPhaseLayerFilter(ToJoltLayer(PhysicsLayer::Character));
            const auto objFilter = world_->NativeSystem()->GetDefaultLayerFilter(ToJoltLayer(PhysicsLayer::Character));
            const JPH::BodyFilter bodyFilter;
            const JPH::ShapeFilter shapeFilter;
            character_->SetShape(nextShape.GetPtr(), 1.5f, bpFilter, objFilter, bodyFilter, shapeFilter, *world_->TempAllocator());
        }
    }
}

void CharacterPhysics::SetState(const Vector3f& position, const Vector3f& velocity)
{
    if (!IsInitialized())
    {
        state_.position = position;
        state_.velocity = velocity;
        return;
    }

    character_->SetPosition(ToJoltRVec3(position));
    character_->SetLinearVelocity(ToJoltVec3(velocity));

    const auto bpFilter = world_->NativeSystem()->GetDefaultBroadPhaseLayerFilter(ToJoltLayer(PhysicsLayer::Character));
    const auto objFilter = world_->NativeSystem()->GetDefaultLayerFilter(ToJoltLayer(PhysicsLayer::Character));
    const JPH::BodyFilter bodyFilter;
    const JPH::ShapeFilter shapeFilter;
    character_->RefreshContacts(bpFilter, objFilter, bodyFilter, shapeFilter, *world_->TempAllocator());
    character_->UpdateGroundVelocity();
    SyncStateFromJolt();
}

Vector3f CharacterPhysics::CancelVelocityTowardsSteepSlopes(const Vector3f& desiredVelocity) const
{
    if (!IsInitialized())
        return desiredVelocity;
    const JPH::Vec3 clamped = character_->CancelVelocityTowardsSteepSlopes(ToJoltVec3(desiredVelocity));
    return FromJoltVec3(clamped);
}

void CharacterPhysics::Step(float dt,
    const Vector3f& desiredVelocity,
    bool allowStickToFloor,
    bool allowWalkStairs)
{
    if (!IsInitialized() || dt <= 0.0f)
        return;

    character_->SetLinearVelocity(ToJoltVec3(desiredVelocity));

    JPH::CharacterVirtual::ExtendedUpdateSettings extSettings;
    extSettings.mStickToFloorStepDown = allowStickToFloor
        ? JPH::Vec3(0.0f, -(std::max)(0.0f, config_.stickToFloorStepDown), 0.0f)
        : JPH::Vec3::sZero();
    extSettings.mWalkStairsStepUp = allowWalkStairs
        ? JPH::Vec3(0.0f, (std::max)(0.0f, config_.maxStepHeight), 0.0f)
        : JPH::Vec3::sZero();
    extSettings.mWalkStairsMinStepForward = 0.02f;
    extSettings.mWalkStairsStepForwardTest = 0.15f;
    extSettings.mWalkStairsStepDownExtra = JPH::Vec3::sZero();

    const auto bpFilter = world_->NativeSystem()->GetDefaultBroadPhaseLayerFilter(ToJoltLayer(PhysicsLayer::Character));
    const auto objFilter = world_->NativeSystem()->GetDefaultLayerFilter(ToJoltLayer(PhysicsLayer::Character));
    const JPH::BodyFilter bodyFilter;
    const JPH::ShapeFilter shapeFilter;

    character_->ExtendedUpdate(
        dt,
        JPH::Vec3(0.0f, config_.gravity, 0.0f),
        extSettings,
        bpFilter,
        objFilter,
        bodyFilter,
        shapeFilter,
        *world_->TempAllocator());

    SyncStateFromJolt();
}

void CharacterPhysics::SyncStateFromJolt()
{
    if (!character_)
        return;

    state_.position = FromJoltVec3(JPH::Vec3(character_->GetPosition()));
    state_.velocity = FromJoltVec3(character_->GetLinearVelocity());

    const auto gs = character_->GetGroundState();
    state_.grounded = (gs == JPH::CharacterBase::EGroundState::OnGround);
    state_.onSteepGround = (gs == JPH::CharacterBase::EGroundState::OnSteepGround);
    state_.supported = character_->IsSupported();

    if (state_.supported)
    {
        Vector3f n = FromJoltVec3(character_->GetGroundNormal());
        if (n.LengthSQ() > 1e-8f)
            n.Normalize();
        else
            n = Vector3f::UNIT_Z;
        state_.groundNormal = n;
        state_.slopeAngleDeg = std::acos(std::clamp(n.z, -1.0f, 1.0f)) * kRadToDeg;
    }
    else
    {
        state_.groundNormal = Vector3f::UNIT_Z;
        state_.slopeAngleDeg = 0.0f;
    }
}

} // namespace Aurora
