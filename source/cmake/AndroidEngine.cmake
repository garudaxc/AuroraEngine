# GaEngine：Android NDK 静态库（与 Windows 主 CMake 共享核心源码清单）。

include("${CMAKE_CURRENT_LIST_DIR}/EngineCoreSources.cmake")

message(STATUS "GaEngine AndroidEngine.cmake: GAENGINE_SOURCE_DIR=${GAENGINE_SOURCE_DIR}")

add_library(gaengine_core STATIC
    ${GAENGINE_SOURCE_DIR}/platform/android/PlatformAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/AndroidFileSystemEssentials.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/GuiAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/LogBackendAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/OpenGLContextEGL.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/GLESRenderDeviceAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/AndroidEngineGlobals.cpp
    ${GA_GL_COMMON_SOURCES}
    ${GA_CORE_COMMON_SOURCES}
    ${GA_TINYXML_SOURCES}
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
