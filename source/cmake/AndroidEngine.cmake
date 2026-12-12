# GaEngine：Android NDK 静态库（拆分系统抽象层 ga_platform_android 与引擎核心/GLES 静态库 gaengine_core）。

include("${CMAKE_CURRENT_LIST_DIR}/EngineCoreSources.cmake")

message(STATUS "GaEngine AndroidEngine.cmake: GAENGINE_SOURCE_DIR=${GAENGINE_SOURCE_DIR}")

find_library(android-log-lib log)
find_library(android-glesv3-lib GLESv3)
find_library(android-egl-lib EGL)

# Shared Android build configuration
add_library(ga_android_build_config INTERFACE)
target_compile_features(ga_android_build_config INTERFACE cxx_std_17)
target_include_directories(ga_android_build_config INTERFACE
    ${GAENGINE_SOURCE_DIR}/engine
    ${GAENGINE_SOURCE_DIR}/ThirdParty
    ${GAENGINE_SOURCE_DIR}/ThirdParty/tinygltf
    ${GAENGINE_SOURCE_DIR}/ThirdParty/TinyXml
    ${GAENGINE_SOURCE_DIR}/platform/android
)
target_compile_definitions(ga_android_build_config INTERFACE GA_PLATFORM_ANDROID=1)

# Non-RHI Android system abstraction layer
add_library(ga_platform_android STATIC
    ${GAENGINE_SOURCE_DIR}/platform/android/PlatformAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/AndroidFileSystem.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/AndroidHost.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/InputAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/ConsoleAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/GuiAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/LogBackendAndroid.cpp
)
set_target_properties(ga_platform_android PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(ga_platform_android PUBLIC
    ga_android_build_config
    ${android-log-lib}
    android
)

# Core cross-platform engine + GLES/EGL backend
add_library(gaengine_core STATIC
    ${GAENGINE_SOURCE_DIR}/platform/android/OpenGLContextEGL.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/GLESRenderDeviceAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/AndroidEngineGlobals.cpp
    ${GA_GL_COMMON_SOURCES}
    ${GA_CORE_COMMON_SOURCES}
    ${GA_TINYXML_SOURCES}
)
set_target_properties(gaengine_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(gaengine_core PUBLIC
    ga_android_build_config
    ga_platform_android
    ${android-glesv3-lib}
    ${android-egl-lib}
)
