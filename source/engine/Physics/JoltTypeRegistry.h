#pragma once

namespace Aurora
{

// Thread-safe, idempotent minimal Jolt Physics initialization.
// Replaces JPH::RegisterTypes() so unused Vehicle/SoftBody/Ragdoll/Skeleton/ObjectStream
// subsystems are never referenced and can be stripped by LTCG / --gc-sections.
void EnsureAuroraPhysicsInitialized();

// Optional explicit teardown (safe to call at shutdown after all PhysicsWorld instances are destroyed).
void ShutdownAuroraPhysics();

bool IsAuroraPhysicsInitialized();

} // namespace Aurora
