cmake_minimum_required(VERSION 3.22)
project(gaengine_native LANGUAGES C CXX)

# 与 Windows 主 CMake 共享核心与 FBXViewer 源码清单；Android 构建已切换至 Vulkan 1.1。
# 原 GLES 测试入口（AndroidOpenGLTestApp.cpp）保留在源码目录中但不再参与构建。
include(../../../../../source/cmake/AndroidEngine.cmake)

add_library(gaengine_native SHARED
    native_bridge.cpp
    AndroidFbxViewerApp.cpp
)

target_compile_features(gaengine_native PRIVATE cxx_std_17)

target_link_libraries(gaengine_native PRIVATE
    ga_fbxviewer_core
    gaengine_core
    android
    ${android-vulkan-lib}
    ${android-log-lib}
)
