# GaEngine：Android NDK 静态库（与 Windows 主 CMake 分离）。
# 当前目标：PlatformAndroid + Log + stdheader，供 JNI .so 链接；后续再追加 engine 其它翻译单元。

get_filename_component(GAENGINE_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

message(STATUS "GaEngine AndroidEngine.cmake: GAENGINE_SOURCE_DIR=${GAENGINE_SOURCE_DIR}")

add_library(gaengine_core STATIC
    ${GAENGINE_SOURCE_DIR}/platform/android/PlatformAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/LogBackendAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/engine/Log.cpp
    ${GAENGINE_SOURCE_DIR}/engine/LogFormat.cpp
    ${GAENGINE_SOURCE_DIR}/engine/stdheader.cpp
)

set_target_properties(gaengine_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_compile_features(gaengine_core PUBLIC cxx_std_17)

target_include_directories(gaengine_core PUBLIC
    ${GAENGINE_SOURCE_DIR}/engine
    ${GAENGINE_SOURCE_DIR}/ThirdParty
)

target_compile_definitions(gaengine_core PUBLIC __ANDROID__)

find_library(android-log-lib log)
target_link_libraries(gaengine_core PUBLIC ${android-log-lib})
