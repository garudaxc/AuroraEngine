# GaEngine：Android NDK 静态库（与 Windows 主 CMake 分离）。

get_filename_component(GAENGINE_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

message(STATUS "GaEngine AndroidEngine.cmake: GAENGINE_SOURCE_DIR=${GAENGINE_SOURCE_DIR}")

add_library(gaengine_core STATIC
    ${GAENGINE_SOURCE_DIR}/platform/android/PlatformAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/AndroidFileSystemEssentials.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/GuiAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/LogBackendAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/OpenGLContextEGL.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/GLESRenderDeviceAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/engine/OpenGL/OpenGLShaderLibrary.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/AndroidEngineGlobals.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Render/RenderDeviceFactory.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/Log.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/LogFormat.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/stdheader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/Application.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/Shader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderLexer.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderParser.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderPreprocessor.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Shader/ShaderSystem/AuroraShaderLoader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Core/Config.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/CGeometry.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Animation/SkeletalAnimation.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Resource/GltfMeshLoader.cpp
    ${GAENGINE_SOURCE_DIR}/engine/System/Util.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/Mesh.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Math/MathObject.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Scene/AABB.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml/tinyxml.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml/tinyxmlparser.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml/tinyxmlerror.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml/tinystr.cpp
)

set_target_properties(gaengine_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_compile_features(gaengine_core PUBLIC cxx_std_17)

target_include_directories(gaengine_core PUBLIC
    ${GAENGINE_SOURCE_DIR}/engine
    ${GAENGINE_SOURCE_DIR}/ThirdParty
    ${GAENGINE_SOURCE_DIR}/ThirdParty/tinygltf
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml
    ${GAENGINE_SOURCE_DIR}/platform/android
)

target_compile_definitions(gaengine_core PUBLIC __ANDROID__)

find_library(android-log-lib log)
find_library(android-glesv3-lib GLESv3)
find_library(android-egl-lib EGL)
target_link_libraries(gaengine_core PUBLIC
    ${android-log-lib}
    ${android-glesv3-lib}
    ${android-egl-lib}
    android
)
