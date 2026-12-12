# Shared cross-platform source lists for Windows CMakeLists.txt and AndroidEngine.cmake.

get_filename_component(GAENGINE_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

set(GA_TINYXML_SOURCES
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml/tinyxml.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml/tinyxmlparser.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml/tinyxmlerror.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml/tinystr.cpp
)

set(GA_CORE_COMMON_SOURCES
    ${GAENGINE_SOURCE_DIR}/engine/core/Log.cpp
    ${GAENGINE_SOURCE_DIR}/engine/core/LogFormat.cpp
    ${GAENGINE_SOURCE_DIR}/engine/core/stdheader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/core/Application.cpp
    ${GAENGINE_SOURCE_DIR}/engine/core/Config.cpp
    ${GAENGINE_SOURCE_DIR}/engine/core/CmdSystem.cpp
    ${GAENGINE_SOURCE_DIR}/engine/core/CVarConfig.cpp
    ${GAENGINE_SOURCE_DIR}/engine/core/EngineCVars.cpp
    ${GAENGINE_SOURCE_DIR}/engine/core/Timer.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Math/MathObject.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/AABB.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Camera.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Mesh.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/CGeometry.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/TangentSpace.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Transform.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Animation/SkeletalAnimation.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/Shader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderManifest.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderProgram.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderLexer.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderParser.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderPreprocessor.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderLoader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/FileSystemCommon.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/GltfMeshLoader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/FileReplacement.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/Texture.cpp
    ${GAENGINE_SOURCE_DIR}/engine/System/Thread.cpp
    ${GAENGINE_SOURCE_DIR}/engine/System/Util.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/BloomPass.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/ConsoleOverlay.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/DiffuseSphericalHarmonics.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/DirectionalShadow.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/FullscreenDraw.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/GPUParticleSystem.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/GizmoDraw.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/HdrScene.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/PostProcess.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/RenderDeviceFactory.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/ShadowRender.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/SkinningPass.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/SkinningRender.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/StudioEnvironment.cpp
)

set(GA_GL_COMMON_SOURCES
    ${GAENGINE_SOURCE_DIR}/engine/OpenGL/GLRenderDeviceBase.cpp
    ${GAENGINE_SOURCE_DIR}/engine/OpenGL/OpenGLShaderLibrary.cpp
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
