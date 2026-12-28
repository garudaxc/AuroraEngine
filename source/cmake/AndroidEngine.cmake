# GaEngine：Android NDK 构建配置（Vulkan 1.1 RHI + 系统抽象层 + 跨平台 FBXViewer）。
#
# 说明：Android 构建链路已移除 GLES/EGL（OpenGLContextEGL.cpp / GLESRenderDeviceAndroid.cpp），
# 改为接入 Vulkan 1.1 RHI（RendererVulkan.cpp / VulkanShaderAssets.cpp）。原 GLES 源码仍保留在仓库中作为参考。

include("${CMAKE_CURRENT_LIST_DIR}/EngineCoreSources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/JoltPhysics.cmake")

message(STATUS "GaEngine AndroidEngine.cmake: GAENGINE_SOURCE_DIR=${GAENGINE_SOURCE_DIR}")

set(_ga_vulkan_sdk_raw "")
if(DEFINED GA_VULKAN_SDK AND NOT "${GA_VULKAN_SDK}" STREQUAL "")
    set(_ga_vulkan_sdk_raw "${GA_VULKAN_SDK}")
elseif(DEFINED ENV{VULKAN_SDK} AND NOT "$ENV{VULKAN_SDK}" STREQUAL "")
    set(_ga_vulkan_sdk_raw "$ENV{VULKAN_SDK}")
endif()

if("${_ga_vulkan_sdk_raw}" STREQUAL "")
    message(FATAL_ERROR "Android Vulkan build requires VULKAN_SDK (or -DGA_VULKAN_SDK=...) pointing to LunarG Vulkan SDK (for Source/SPIRV-Reflect).")
endif()
file(TO_CMAKE_PATH "${_ga_vulkan_sdk_raw}" ga_vulkan_sdk)
set(ga_spirv_reflect "${ga_vulkan_sdk}/Source/SPIRV-Reflect")
if(NOT EXISTS "${ga_spirv_reflect}/spirv_reflect.c")
    message(FATAL_ERROR "Vulkan SDK SPIRV-Reflect sources not found under: ${ga_spirv_reflect}")
endif()

option(GA_ENABLE_AGENT_RUNTIME "Enable AgentServer runtime control plane" ON)

find_library(android-log-lib log)
find_library(android-vulkan-lib vulkan)
find_library(android-z-lib z)
if(NOT android-vulkan-lib)
    message(FATAL_ERROR "NDK Vulkan library (libvulkan.so) not found; ensure ANDROID_PLATFORM >= android-24.")
endif()
if(NOT android-z-lib)
    message(FATAL_ERROR "NDK zlib library (libz.so) not found.")
endif()

# Shared Android build configuration
add_library(ga_android_build_config INTERFACE)
target_compile_features(ga_android_build_config INTERFACE cxx_std_17)
target_include_directories(ga_android_build_config INTERFACE
    ${GAENGINE_SOURCE_DIR}/engine
    ${GAENGINE_SOURCE_DIR}/ThirdParty
    ${GAENGINE_SOURCE_DIR}/ThirdParty/tinygltf
    ${GAENGINE_SOURCE_DIR}/ThirdParty/imgui
    ${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/vulkan
    ${GAENGINE_SOURCE_DIR}/ThirdParty/ufbx
    ${GAENGINE_SOURCE_DIR}/platform/android
    ${GAENGINE_SOURCE_DIR}/platform/mobile
)
target_compile_definitions(ga_android_build_config INTERFACE
    GA_PLATFORM_ANDROID=1
    GA_VULKAN_LOOSE_ASSETS=1
    USE_VULKAN=1
    VK_USE_PLATFORM_ANDROID_KHR=1
)
if(GA_ENABLE_AGENT_RUNTIME)
    target_compile_definitions(ga_android_build_config INTERFACE GA_ENABLE_AGENT_RUNTIME=1)
else()
    target_compile_definitions(ga_android_build_config INTERFACE GA_ENABLE_AGENT_RUNTIME=0)
endif()

# Android third-party libraries (stb_image, ufbx, bc7enc_rdo, ImGui + Vulkan, ImGuizmo, SPIRV-Reflect)
add_library(ga_android_thirdparty STATIC
    ${GAENGINE_SOURCE_DIR}/ThirdParty/stb/stb_image.c
    ${GAENGINE_SOURCE_DIR}/ThirdParty/pcg/pcg_basic.c
    ${GAENGINE_SOURCE_DIR}/ThirdParty/ufbx/ufbx.c
    ${GAENGINE_SOURCE_DIR}/ThirdParty/bc7enc_rdo/bc7enc.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/bc7enc_rdo/rgbcx.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/imgui.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/imgui_draw.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/imgui_widgets.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/vulkan/imgui_impl_vulkan.cpp
    ${GAENGINE_SOURCE_DIR}/ThirdParty/ImGuizmo/ImGuizmo.cpp
    "${ga_spirv_reflect}/spirv_reflect.c"
)
set_target_properties(ga_android_thirdparty PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ga_android_thirdparty PRIVATE "${ga_spirv_reflect}")
target_compile_definitions(ga_android_thirdparty PRIVATE RGBCX_USE_SMALLER_TABLES=1)
target_compile_options(ga_android_thirdparty PRIVATE -w)
target_link_libraries(ga_android_thirdparty PUBLIC ga_android_build_config)

# Non-RHI Android system abstraction layer
add_library(ga_platform_android STATIC
    ${GAENGINE_SOURCE_DIR}/platform/android/PlatformAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/AndroidFileSystem.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/AndroidHost.cpp
    ${GAENGINE_SOURCE_DIR}/platform/mobile/MobileAgentSocket.cpp
    ${GAENGINE_SOURCE_DIR}/platform/mobile/MobileFrameReadback.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/InputAndroid.cpp
    ${GAENGINE_SOURCE_DIR}/platform/mobile/ConsoleLog.cpp
    ${GAENGINE_SOURCE_DIR}/platform/mobile/GuiTouch.cpp
    ${GAENGINE_SOURCE_DIR}/platform/android/LogBackendAndroid.cpp
)
set_target_properties(ga_platform_android PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(ga_platform_android PUBLIC
    ga_android_build_config
    ga_android_thirdparty
    ${android-log-lib}
    ${android-z-lib}
    android
)

# Vulkan 1.1 RHI backend
add_library(ga_vulkan STATIC
    ${GA_VULKAN_COMMON_SOURCES}
)
set_target_properties(ga_vulkan PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ga_vulkan PRIVATE "${ga_spirv_reflect}")
target_link_libraries(ga_vulkan PUBLIC
    ga_android_build_config
    ga_android_thirdparty
    ga_platform_android
    ${android-vulkan-lib}
)

# Core cross-platform engine
add_library(gaengine_core STATIC
    ${GAENGINE_SOURCE_DIR}/platform/mobile/VulkanEngineGlobals.cpp
    ${GA_CORE_COMMON_SOURCES}
)
set_target_properties(gaengine_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(gaengine_core PRIVATE ga_mesh_simplifier PUBLIC
    ga_android_build_config
    ga_android_thirdparty
    ga_platform_android
    ga_vulkan
    ga_jolt
)

# An APK owns one application, while the platform, runtime and Vulkan targets are shared.
set(GA_ANDROID_SAMPLE FBXViewer CACHE STRING "Android application (FBXViewer or CharacterSample)")
if(GA_ANDROID_SAMPLE STREQUAL "CharacterSample")
    target_compile_definitions(gaengine_core PRIVATE GA_MOBILE_RENDER=1)
    target_compile_definitions(ga_vulkan PRIVATE GA_MOBILE_RENDER=1)
    set(_char_dir "${GAENGINE_SOURCE_DIR}/sample/CharacterSample")
    add_library(ga_character_core STATIC
        "${_char_dir}/CharacterSample.cpp"
        "${_char_dir}/DemoSession.cpp"
        "${_char_dir}/NightLighting.cpp"
        "${_char_dir}/InspectionSession.cpp"
        "${_char_dir}/CharacterLocomotion.cpp"
        "${_char_dir}/MobileControls.cpp"
    )
    set_target_properties(ga_character_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(ga_character_core PUBLIC "${_char_dir}")
    target_compile_definitions(ga_character_core PUBLIC GA_ANDROID_CHARACTER=1 GA_ENABLE_AUDIO=0)
    target_link_libraries(ga_character_core PUBLIC gaengine_core)
    return()
elseif(NOT GA_ANDROID_SAMPLE STREQUAL "FBXViewer")
    message(FATAL_ERROR "Unexpected GA_ANDROID_SAMPLE=${GA_ANDROID_SAMPLE}")
endif()

# Cross-platform FBXViewer core
add_library(ga_fbxviewer_core STATIC
    ${GA_FBXVIEWER_CORE_SOURCES}
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer/MobileFbxViewer.cpp
)
set_target_properties(ga_fbxviewer_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ga_fbxviewer_core PUBLIC
    ${GAENGINE_SOURCE_DIR}/sample/FBXViewer
)
target_link_libraries(ga_fbxviewer_core PUBLIC
    gaengine_core
)
