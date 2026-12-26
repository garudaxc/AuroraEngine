#include "Core/stdheader.h"
#include "Physics/JoltTypeRegistry.h"
#include "Core/Log.h"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Color.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/Core/RTTI.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/GroupFilter.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/PhysicsMaterial.h>
#include <Jolt/Physics/Collision/PhysicsMaterialSimple.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/CompoundShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/EmptyShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/TriangleShape.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace Aurora
{
namespace
{

std::mutex gPhysicsInitMutex;
bool gPhysicsInitialized = false;

void AuroraJoltTrace(const char* inFmt, ...)
{
    char buffer[1024];
    va_list args;
    va_start(args, inFmt);
    std::vsnprintf(buffer, sizeof(buffer), inFmt, args);
    va_end(args);
    if (GLog)
        GLog->Info("[Jolt] %s", buffer);
}

#ifdef JPH_ENABLE_ASSERTS
bool AuroraJoltAssertFailed(const char* inExpression, const char* inMessage, const char* inFile, JPH::uint inLine)
{
    if (GLog)
    {
        GLog->Error("[Jolt Assert] %s:%u: (%s) %s",
            inFile ? inFile : "?", inLine,
            inExpression ? inExpression : "",
            inMessage ? inMessage : "");
    }
    else
    {
        std::fprintf(stderr, "[Jolt Assert] %s:%u: (%s) %s\n",
            inFile ? inFile : "?", inLine,
            inExpression ? inExpression : "",
            inMessage ? inMessage : "");
    }
    return false; // do not hard-break headless/unit tests; log loudly
}
#endif

} // namespace

void EnsureAuroraPhysicsInitialized()
{
    std::lock_guard<std::mutex> lock(gPhysicsInitMutex);
    if (gPhysicsInitialized)
        return;

    JPH::RegisterDefaultAllocator();
    JPH::Trace = AuroraJoltTrace;
    JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = AuroraJoltAssertFailed;)

    if (JPH::Factory::sInstance == nullptr)
        JPH::Factory::sInstance = new JPH::Factory();

    JPH::CollisionDispatch::sInit();

    // Register base classes first (exact order expected by Jolt CollisionDispatch)
    JPH::CompoundShape::sRegister();
    JPH::ConvexShape::sRegister();

    // Compound shapes
    JPH::StaticCompoundShape::sRegister();

    // Leaf shapes whitelisted by AuroraEngine
    JPH::TriangleShape::sRegister();
    JPH::PlaneShape::sRegister();
    JPH::SphereShape::sRegister();
    JPH::BoxShape::sRegister();
    JPH::CapsuleShape::sRegister();
    JPH::CylinderShape::sRegister();
    JPH::MeshShape::sRegister();
    JPH::ConvexHullShape::sRegister();
    JPH::HeightFieldShape::sRegister();

    // Decorated / empty shapes registered last so simple dispatch runs first
    JPH::RotatedTranslatedShape::sRegister();
    JPH::ScaledShape::sRegister();
    JPH::EmptyShape::sRegister();

    // Minimal RTTI factory registration (excludes Vehicle/SoftBody/Ragdoll/Skeleton/JointConstraints)
    const JPH::RTTI* types[] = {
        JPH_RTTI(JPH::CompoundShapeSettings),
        JPH_RTTI(JPH::StaticCompoundShapeSettings),
        JPH_RTTI(JPH::TriangleShapeSettings),
        JPH_RTTI(JPH::PlaneShapeSettings),
        JPH_RTTI(JPH::SphereShapeSettings),
        JPH_RTTI(JPH::BoxShapeSettings),
        JPH_RTTI(JPH::CapsuleShapeSettings),
        JPH_RTTI(JPH::CylinderShapeSettings),
        JPH_RTTI(JPH::ScaledShapeSettings),
        JPH_RTTI(JPH::MeshShapeSettings),
        JPH_RTTI(JPH::ConvexHullShapeSettings),
        JPH_RTTI(JPH::HeightFieldShapeSettings),
        JPH_RTTI(JPH::RotatedTranslatedShapeSettings),
        JPH_RTTI(JPH::EmptyShapeSettings),
        JPH_RTTI(JPH::PhysicsMaterial),
        JPH_RTTI(JPH::PhysicsMaterialSimple),
        JPH_RTTI(JPH::GroupFilter),
        JPH_RTTI(JPH::GroupFilterTable),
        JPH_RTTI(JPH::BodyCreationSettings),
    };
    JPH::Factory::sInstance->Register(types, static_cast<JPH::uint>(std::size(types)));

    if (JPH::PhysicsMaterial::sDefault == nullptr)
        JPH::PhysicsMaterial::sDefault = new JPH::PhysicsMaterialSimple("Default", JPH::Color::sGrey);

    gPhysicsInitialized = true;
}

void ShutdownAuroraPhysics()
{
    std::lock_guard<std::mutex> lock(gPhysicsInitMutex);
    if (!gPhysicsInitialized)
        return;

    if (JPH::Factory::sInstance != nullptr)
    {
        JPH::Factory::sInstance->Clear();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
    JPH::PhysicsMaterial::sDefault = nullptr;
    gPhysicsInitialized = false;
}

bool IsAuroraPhysicsInitialized()
{
    std::lock_guard<std::mutex> lock(gPhysicsInitMutex);
    return gPhysicsInitialized;
}

} // namespace Aurora
