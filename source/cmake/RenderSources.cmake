# Shared by Windows, Android and HarmonyOS. Platform-specific additions stay in their targets.
# HairPass.cpp is selected by HairSample.cmake, TextureGenerator.cpp by TextureGen.cmake.
set(GA_RENDER_COMMON_SOURCES
    Characters/SceneSkinnedPass.cpp
    Characters/SkinSssLut.cpp
    Characters/SkinnedModel.cpp
    Characters/SkinningPass.cpp
    Characters/SkinningRender.cpp

    Common/CameraProjectionUtils.cpp
    Common/FullscreenDraw.cpp

    Diagnostics/ConsoleOverlay.cpp
    Diagnostics/GizmoDraw.cpp
    Diagnostics/ProfilerOverlay.cpp
    Diagnostics/RenderVisualization.cpp
    Diagnostics/SceneDiagnostics.cpp
    Diagnostics/SceneInspectorUi.cpp

    Environment/AtmosphereFog.cpp
    Environment/CloudBake.cpp
    Environment/InfiniteGround.cpp
    Environment/PhysicalSky.cpp
    Environment/StudioEnvironment.cpp

    Lighting/ClusteredLighting.cpp
    Lighting/DiffuseSphericalHarmonics.cpp
    Lighting/DirectionalShadow.cpp
    Lighting/LightRig.cpp
    Lighting/RtShadowPass.cpp
    Lighting/RtaoPass.cpp
    Lighting/ShadowRender.cpp

    MeshGen/DualContouring.cpp
    MeshGen/GlbExporter.cpp
    MeshGen/Heightfield2D.cpp
    MeshGen/MeshBevel.cpp
    MeshGen/MeshGraph.cpp
    MeshGen/MeshMasks.cpp
    MeshGen/MeshOps.cpp
    MeshGen/MeshQuality.cpp
    MeshGen/MeshRefine.cpp
    MeshGen/MeshRetriangulate.cpp
    MeshGen/MeshSimplify.cpp
    MeshGen/MeshTopology.cpp
    MeshGen/ProceduralMaterial.cpp
    MeshGen/ProceduralMesh.cpp
    MeshGen/ProfileMesh.cpp
    MeshGen/Sdf2D.cpp
    MeshGen/Sdf3D.cpp
    MeshGen/SdfNoise.cpp
    MeshGen/SurfaceGraph.cpp
    MeshGen/SurfaceLayers.cpp
    MeshGen/TriangleTree.cpp

    Ocean/OceanRenderer.cpp
    Ocean/OceanSpectrum.cpp
    Ocean/OceanWaves.cpp

    Particles/GPUParticleSystem.cpp
    Particles/ParticleEffectPass.cpp
    Particles/SceneParticlePass.cpp

    Pipeline/FrameComposer.cpp
    Pipeline/SceneDynamicRenderer.cpp
    Pipeline/SceneRenderExtractor.cpp
    Pipeline/SceneRenderer.cpp

    PostProcess/BloomPass.cpp
    PostProcess/HdrScene.cpp
    PostProcess/PostProcess.cpp
    PostProcess/SurfaceFocus.cpp

    RHI/RenderDeviceFactory.cpp
    RHI/RhiDebug.cpp

    Reflections/ReflectionPyramid.cpp

    Terrain/TerrainFeatures.cpp
    Terrain/TerrainGenerator.cpp
    Terrain/TerrainHydrology.cpp
    Terrain/TerrainRiver.cpp
    Terrain/TerrainWatershed.cpp
    Terrain/TerrainRenderer.cpp

    TextureGen/MarkingAtlas.cpp
    TextureGen/SurfaceArchive.cpp
    TextureGen/SurfaceBaker.cpp
    TextureGen/SurfacePlan.cpp
    TextureGen/TextureGraph.cpp

    Textures/AsyncBlockCompressor.cpp
    Textures/GpuTextureCache.cpp
    Textures/ManagedTexture.cpp

    Visibility/GpuDrivenScene.cpp
    Visibility/HiZPass.cpp
)
list(TRANSFORM GA_RENDER_COMMON_SOURCES PREPEND "${GAENGINE_SOURCE_DIR}/engine/Render/")
