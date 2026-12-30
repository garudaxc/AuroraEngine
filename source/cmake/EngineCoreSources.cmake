# Source lists shared by Windows, Android and HarmonyOS.

get_filename_component(GAENGINE_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# Both runtime MeshGen and offline AssetIngest use the same attribute-aware simplifier.
add_library(ga_mesh_simplifier STATIC
    "${GAENGINE_SOURCE_DIR}/ThirdParty/meshoptimizer/allocator.cpp"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/meshoptimizer/simplifier.cpp")
target_compile_features(ga_mesh_simplifier PUBLIC cxx_std_17)
target_include_directories(ga_mesh_simplifier PUBLIC "${GAENGINE_SOURCE_DIR}/ThirdParty/meshoptimizer")
set_target_properties(ga_mesh_simplifier PROPERTIES POSITION_INDEPENDENT_CODE ON)

include("${CMAKE_CURRENT_LIST_DIR}/RenderSources.cmake")

set(GA_CORE_COMMON_SOURCES
    ${GAENGINE_SOURCE_DIR}/engine/Core/Log.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/LogFormat.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/stdheader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/Application.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/Config.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/CmdSystem.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/CVarConfig.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/EngineCVars.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/Profiler.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/FrameCapture.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/StartupProfiler.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/Timer.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/SimulationControl.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/InspectHub.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/CheckpointRegistry.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/AgentSchema.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/AgentServer.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/Reflection.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/Serialization.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/DeterministicRandom.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Math/MathObject.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Scene/AABB.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/AudioSource.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/CGeometry.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/ColliderComponent.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/InputInjector.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/InputState.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/InstanceComponent.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/LODGroupComponent.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/ParticleEffect.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/ParticleEffectComponent.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Scene.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/SceneComponent.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/SceneComponents.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/SceneNode.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/SceneRuntime.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/SceneSpatialIndex.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/TangentSpace.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/TerrainComponent.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Transform.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/PrefabMarkings.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/ProceduralAssetLibrary.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/ProceduralBuild.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/ProceduralPrefab.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/ProceduralPrefabCompiler.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/ProceduralPreview.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/ProceduralQuality.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/SceneGeneration.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/SceneRecipe.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/SurfaceBinding.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Procedural/SurfaceDistribution.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Scene/Agent/ProceduralAgent.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Agent/SceneAgentBridge.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Agent/TerrainPhysicsAgent.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Motion/MotionAgent.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Motion/MotionDefinition.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Motion/MotionDrive.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Motion/MotionRuntime.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Motion/MotionPose.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Motion/HumanoidPose.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Motion/Quadruped.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Animation/BlendCheckpoint.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Animation/SkeletalAnimation.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Animation/SkeletonRetarget.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Shader/Shader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderManifest.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderProgram.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderLexer.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderParser.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderPreprocessor.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderLoader.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Resource/AssetCatalog.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/AuroraMesh.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/FileSystemCommon.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/FbxAnimationLoader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/GltfMeshLoader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/GltfSceneLoader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/GltfStaticScene.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/Ktx2Loader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/FileReplacement.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/Texture.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/TextureSource.cpp

    ${GAENGINE_SOURCE_DIR}/engine/System/Thread.cpp
    ${GAENGINE_SOURCE_DIR}/engine/System/Util.cpp

    ${GAENGINE_SOURCE_DIR}/engine/Physics/JoltTypeRegistry.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Physics/ColliderLoader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Physics/PhysicsWorld.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Physics/CharacterPhysics.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Physics/CharacterController.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Physics/CameraCollision.cpp

    ${GA_RENDER_COMMON_SOURCES}
)

set(GA_GL_COMMON_SOURCES
    ${GAENGINE_SOURCE_DIR}/engine/OpenGL/GLRenderDeviceBase.cpp
    ${GAENGINE_SOURCE_DIR}/engine/OpenGL/OpenGLShaderLibrary.cpp
)

set(GA_VULKAN_COMMON_SOURCES
    ${GAENGINE_SOURCE_DIR}/engine/vulkan/RendererVulkan.cpp
    ${GAENGINE_SOURCE_DIR}/engine/vulkan/VulkanResources.cpp
    ${GAENGINE_SOURCE_DIR}/engine/vulkan/VulkanPipelines.cpp
    ${GAENGINE_SOURCE_DIR}/engine/vulkan/VulkanGui.cpp
    ${GAENGINE_SOURCE_DIR}/engine/vulkan/VulkanShaderAssets.cpp
)

set(GA_FBXVIEWER_CORE_SOURCES
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/TextureChannelScript.cpp
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/FbxTextureRouting.cpp
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/FbxAnimation.cpp
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/FbxScene.cpp
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/FbxPreviewView.cpp
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/FbxPreviewSession.cpp
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/FbxPreviewRenderer.cpp
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/FbxPreviewUiTheme.cpp
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/FbxPreviewUi.cpp
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/FbxPreviewController.cpp
)
