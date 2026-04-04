cmake_minimum_required(VERSION 3.22)
project(gaengine_native LANGUAGES CXX)

# 与 Windows 主 CMake 分离；引擎 static 库将在此 include 并逐步链接（见 source/cmake/AndroidEngine.cmake）。
include(../../../../../source/cmake/AndroidEngine.cmake)

add_library(gaengine_native SHARED
    native_bridge.cpp
    AndroidOpenGLTestApp.cpp
)

target_compile_features(gaengine_native PRIVATE cxx_std_17)

target_include_directories(gaengine_native PRIVATE
    ${GAENGINE_SOURCE_DIR}/engine
    ${GAENGINE_SOURCE_DIR}/ThirdParty
    ${GAENGINE_SOURCE_DIR}/platform/android
)

target_link_libraries(gaengine_native PRIVATE
    gaengine_core
    android
    EGL
    GLESv3
)

find_library(log-lib log)
target_link_libraries(gaengine_native PRIVATE ${log-lib})
