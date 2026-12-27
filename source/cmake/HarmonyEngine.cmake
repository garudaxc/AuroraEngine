include("${CMAKE_CURRENT_LIST_DIR}/EngineCoreSources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/JoltPhysics.cmake")

if(NOT CMAKE_SYSTEM_NAME STREQUAL "OHOS")
    message(FATAL_ERROR "HarmonyEngine requires the HarmonyOS native CMake toolchain.")
endif()

if(NOT GA_VULKAN_SDK)
    set(GA_VULKAN_SDK "$ENV{VULKAN_SDK}")
endif()
file(TO_CMAKE_PATH "${GA_VULKAN_SDK}" vulkan_sdk)
set(reflect "${vulkan_sdk}/Source/SPIRV-Reflect")
if(NOT EXISTS "${reflect}/spirv_reflect.c")
    message(FATAL_ERROR "Set VULKAN_SDK or GA_VULKAN_SDK to a LunarG SDK containing Source/SPIRV-Reflect.")
endif()

option(GA_ENABLE_AGENT_RUNTIME "Enable AgentServer runtime control plane" ON)

add_library(ga_ohos_build_config INTERFACE)
target_compile_features(ga_ohos_build_config INTERFACE cxx_std_17)
target_include_directories(ga_ohos_build_config INTERFACE
    "${GAENGINE_SOURCE_DIR}/engine"
    "${GAENGINE_SOURCE_DIR}/ThirdParty"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/tinygltf"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/imgui"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/vulkan"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/ufbx"
    "${GAENGINE_SOURCE_DIR}/platform/mobile"
    "${GAENGINE_SOURCE_DIR}/platform/ohos")
target_compile_definitions(ga_ohos_build_config INTERFACE
    GA_PLATFORM_OHOS=1 GA_VULKAN_LOOSE_ASSETS=1 USE_VULKAN=1 VK_USE_PLATFORM_OHOS=1)
if(GA_ENABLE_AGENT_RUNTIME)
    target_compile_definitions(ga_ohos_build_config INTERFACE GA_ENABLE_AGENT_RUNTIME=1)
else()
    target_compile_definitions(ga_ohos_build_config INTERFACE GA_ENABLE_AGENT_RUNTIME=0)
endif()

add_library(ga_ohos_thirdparty STATIC
    "${GAENGINE_SOURCE_DIR}/ThirdParty/stb/stb_image.c"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/pcg/pcg_basic.c"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/ufbx/ufbx.c"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/bc7enc_rdo/bc7enc.cpp"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/bc7enc_rdo/rgbcx.cpp"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/imgui.cpp"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/imgui_draw.cpp"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/imgui_widgets.cpp"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/imgui/vulkan/imgui_impl_vulkan.cpp"
    "${GAENGINE_SOURCE_DIR}/ThirdParty/ImGuizmo/ImGuizmo.cpp"
    "${reflect}/spirv_reflect.c")
target_link_libraries(ga_ohos_thirdparty PUBLIC ga_ohos_build_config)
target_compile_definitions(ga_ohos_thirdparty PRIVATE RGBCX_USE_SMALLER_TABLES=1)
target_compile_options(ga_ohos_thirdparty PRIVATE -w)

add_library(ga_platform_ohos OBJECT
    "${GAENGINE_SOURCE_DIR}/platform/ohos/HarmonyPlatform.cpp"
    "${GAENGINE_SOURCE_DIR}/platform/ohos/HarmonyHost.cpp"
    "${GAENGINE_SOURCE_DIR}/platform/mobile/MobileAgentSocket.cpp"
    "${GAENGINE_SOURCE_DIR}/platform/mobile/MobileFrameReadback.cpp"
    "${GAENGINE_SOURCE_DIR}/platform/mobile/ConsoleLog.cpp"
    "${GAENGINE_SOURCE_DIR}/platform/mobile/GuiTouch.cpp"
    "${GAENGINE_SOURCE_DIR}/platform/mobile/VulkanEngineGlobals.cpp")
target_link_libraries(ga_platform_ohos PUBLIC ga_ohos_build_config hilog_ndk.z native_window rawfile.z z)

add_library(gaengine_core STATIC
    ${GA_CORE_COMMON_SOURCES}
    ${GA_VULKAN_COMMON_SOURCES})
target_include_directories(gaengine_core PRIVATE "${reflect}")
target_link_libraries(gaengine_core PRIVATE ga_mesh_simplifier PUBLIC ga_platform_ohos ga_ohos_thirdparty ga_jolt vulkan)

add_library(ga_fbxviewer_core STATIC
    ${GA_FBXVIEWER_CORE_SOURCES}
    "${GAENGINE_SOURCE_DIR}/sample/FBXViewer/MobileFbxViewer.cpp")
target_include_directories(ga_fbxviewer_core PUBLIC "${GAENGINE_SOURCE_DIR}/sample/FBXViewer")
target_link_libraries(ga_fbxviewer_core PUBLIC gaengine_core)

set_target_properties(ga_platform_ohos ga_ohos_thirdparty gaengine_core ga_fbxviewer_core
    PROPERTIES POSITION_INDEPENDENT_CODE ON)
