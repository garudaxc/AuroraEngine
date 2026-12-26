# Shared trimmed Jolt Physics v5.3.0 static library (Windows / Android / HarmonyOS).
#
# Three-layer footprint trimming:
#   1. Compile-time macros: disable ObjectStream, DebugRenderer, Profiler, DoublePrecision;
#      use 16-bit ObjectLayer and Debug-only asserts.
#   2. Strict source whitelist: exclude Vehicle, Ragdoll, Skeleton, Renderer, ObjectStream
#      serializers, PhysicsScene, heavy mechanical constraints, and unused shape variants;
#      replace JPH::RegisterTypes() with RegisterAuroraPhysicsTypes().
#   3. Link-time dead code stripping (/Gy + /LTCG + /OPT:REF on MSVC; -ffunction-sections on Clang).

if(TARGET ga_jolt)
    return()
endif()

if(NOT DEFINED GAENGINE_SOURCE_DIR)
    get_filename_component(GAENGINE_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

set(GA_JOLT_ROOT "${GAENGINE_SOURCE_DIR}/ThirdParty/Jolt/Jolt")

set(GA_JOLT_SOURCES
    # AABBTree & TriangleSplitter (required by MeshShape)
    ${GA_JOLT_ROOT}/AABBTree/AABBTreeBuilder.cpp
    ${GA_JOLT_ROOT}/TriangleSplitter/TriangleSplitter.cpp
    ${GA_JOLT_ROOT}/TriangleSplitter/TriangleSplitterBinning.cpp
    ${GA_JOLT_ROOT}/TriangleSplitter/TriangleSplitterMean.cpp

    # Core runtime
    ${GA_JOLT_ROOT}/Core/Color.cpp
    ${GA_JOLT_ROOT}/Core/Factory.cpp
    ${GA_JOLT_ROOT}/Core/IssueReporting.cpp
    ${GA_JOLT_ROOT}/Core/JobSystemSingleThreaded.cpp
    ${GA_JOLT_ROOT}/Core/JobSystemThreadPool.cpp
    ${GA_JOLT_ROOT}/Core/JobSystemWithBarrier.cpp
    ${GA_JOLT_ROOT}/Core/LinearCurve.cpp
    ${GA_JOLT_ROOT}/Core/Memory.cpp
    ${GA_JOLT_ROOT}/Core/Profiler.cpp
    ${GA_JOLT_ROOT}/Core/RTTI.cpp
    ${GA_JOLT_ROOT}/Core/Semaphore.cpp
    ${GA_JOLT_ROOT}/Core/StringTools.cpp
    ${GA_JOLT_ROOT}/Core/TickCounter.cpp

    # Geometry & Math
    ${GA_JOLT_ROOT}/Geometry/ConvexHullBuilder.cpp
    ${GA_JOLT_ROOT}/Geometry/ConvexHullBuilder2D.cpp
    ${GA_JOLT_ROOT}/Geometry/Indexify.cpp
    ${GA_JOLT_ROOT}/Geometry/OrientedBox.cpp
    ${GA_JOLT_ROOT}/Math/Vec3.cpp

    # Base SerializableObject (needed by ShapeSettings / BodyCreationSettings even without JPH_OBJECT_STREAM)
    ${GA_JOLT_ROOT}/ObjectStream/SerializableObject.cpp

    # Rigid body core
    ${GA_JOLT_ROOT}/Physics/Body/Body.cpp
    ${GA_JOLT_ROOT}/Physics/Body/BodyCreationSettings.cpp
    ${GA_JOLT_ROOT}/Physics/Body/BodyInterface.cpp
    ${GA_JOLT_ROOT}/Physics/Body/BodyManager.cpp
    ${GA_JOLT_ROOT}/Physics/Body/MassProperties.cpp
    ${GA_JOLT_ROOT}/Physics/Body/MotionProperties.cpp

    # CharacterVirtual kinematic controller (M1.4)
    ${GA_JOLT_ROOT}/Physics/Character/CharacterBase.cpp
    ${GA_JOLT_ROOT}/Physics/Character/CharacterVirtual.cpp

    # BroadPhase & NarrowPhase collision core
    ${GA_JOLT_ROOT}/Physics/Collision/BroadPhase/BroadPhase.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/BroadPhase/BroadPhaseQuadTree.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/BroadPhase/QuadTree.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/CastConvexVsTriangles.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/CastSphereVsTriangles.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/CollideConvexVsTriangles.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/CollideSphereVsTriangles.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/CollisionDispatch.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/CollisionGroup.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/EstimateCollisionResponse.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/GroupFilter.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/GroupFilterTable.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/ManifoldBetweenTwoFaces.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/NarrowPhaseQuery.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/NarrowPhaseStats.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/PhysicsMaterial.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/PhysicsMaterialSimple.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/TransformedShape.cpp

    # Whitelisted shapes only (no SoftBodyShape / MutableCompound / Tapered / OffsetCenterOfMass)
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/BoxShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/CapsuleShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/CompoundShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/ConvexHullShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/ConvexShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/CylinderShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/DecoratedShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/EmptyShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/HeightFieldShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/MeshShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/PlaneShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/RotatedTranslatedShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/ScaledShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/Shape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/SphereShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/StaticCompoundShape.cpp
    ${GA_JOLT_ROOT}/Physics/Collision/Shape/TriangleShape.cpp

    # Contact solver & PhysicsSystem core (no mechanical joint constraints, Vehicle, Ragdoll, Skeleton, Renderer)
    ${GA_JOLT_ROOT}/Physics/Constraints/Constraint.cpp
    ${GA_JOLT_ROOT}/Physics/Constraints/ConstraintManager.cpp
    ${GA_JOLT_ROOT}/Physics/Constraints/ContactConstraintManager.cpp
    ${GA_JOLT_ROOT}/Physics/DeterminismLog.cpp
    ${GA_JOLT_ROOT}/Physics/IslandBuilder.cpp
    ${GA_JOLT_ROOT}/Physics/LargeIslandSplitter.cpp
    ${GA_JOLT_ROOT}/Physics/PhysicsSystem.cpp
    ${GA_JOLT_ROOT}/Physics/PhysicsUpdateContext.cpp
    ${GA_JOLT_ROOT}/Physics/StateRecorderImpl.cpp

    # Minimal SoftBody motion hooks referenced by PhysicsSystem::Update (never registered; stripped by LTCG/GC)
    ${GA_JOLT_ROOT}/Physics/SoftBody/SoftBodyMotionProperties.cpp
    ${GA_JOLT_ROOT}/Physics/SoftBody/SoftBodyShape.cpp
    ${GA_JOLT_ROOT}/Physics/SoftBody/SoftBodySharedSettings.cpp
)

add_library(ga_jolt STATIC ${GA_JOLT_SOURCES})
target_compile_features(ga_jolt PUBLIC cxx_std_17)
target_include_directories(ga_jolt PUBLIC "${GAENGINE_SOURCE_DIR}/ThirdParty/Jolt")
set_target_properties(ga_jolt PROPERTIES POSITION_INDEPENDENT_CODE ON)

# PUBLIC ABI-affecting compile definitions (must match every translation unit including Jolt headers)
target_compile_definitions(ga_jolt PUBLIC
    JPH_OBJECT_LAYER_BITS=16
    "$<$<CONFIG:Debug>:JPH_ENABLE_ASSERTS>"
)

if(MSVC)
    target_compile_options(ga_jolt PRIVATE /W0 /Gy)
    target_compile_definitions(ga_jolt PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_compile_options(ga_jolt PRIVATE -w -ffunction-sections -fdata-sections)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows")
        target_compile_options(ga_jolt PUBLIC -pthread)
    endif()
endif()
