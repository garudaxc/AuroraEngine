cmake_minimum_required(VERSION 3.15)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(PROJ_NAME AuroraEngine)

project(${PROJ_NAME})

include(CTest)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/EngineCoreSources.cmake")

message("CMAKE_HOST_WIN32 " ${CMAKE_HOST_WIN32})
message("project name " ${CMAKE_PROJECT_NAME})
message("project binary dir " ${PROJECT_BINARY_DIR})
message("use vulkan " ${USE_VULKAN})
message("use DX11 " ${USE_DX11})

macro(source_group_by_dir source_files)
    if(MSVC)
        set(sgbd_cur_dir ${CMAKE_CURRENT_SOURCE_DIR})

        foreach(sgbd_file ${${source_files}})
            string(REGEX REPLACE ${sgbd_cur_dir}/\(.*\) \\1 sgbd_fpath ${sgbd_file})
            string(REGEX REPLACE "\(.*\)/.*" \\1 sgbd_group_name ${sgbd_fpath})
            string(COMPARE EQUAL ${sgbd_fpath} ${sgbd_group_name} sgbd_nogroup)
            string(REPLACE "/" "\\" sgbd_group_name ${sgbd_group_name})
            if(sgbd_nogroup)
                set(sgbd_group_name "\\")
            endif(sgbd_nogroup)
            source_group(${sgbd_group_name} FILES ${sgbd_file})
        endforeach(sgbd_file)
    endif(MSVC)
endmacro(source_group_by_dir)

if(WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    # Replace MSVC's default speed optimization in Release builds.
    foreach(language C CXX)
        string(REGEX REPLACE "(^|[ \t])[-/]O2([ \t]|$)" "\\1/O1\\2"
            CMAKE_${language}_FLAGS_RELEASE "${CMAKE_${language}_FLAGS_RELEASE}")
    endforeach()
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    add_link_options($<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
endif()

# Shared build configuration interface
add_library(ga_build_config INTERFACE)
target_compile_features(ga_build_config INTERFACE cxx_std_17)
target_include_directories(ga_build_config INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/engine
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/imgui
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/tinygltf
)
target_compile_definitions(ga_build_config INTERFACE _CRT_SECURE_NO_WARNINGS)
option(GA_ENABLE_AGENT_RUNTIME "Enable built-in AI Agent runtime control and introspection" ON)
if(GA_ENABLE_AGENT_RUNTIME)
    target_compile_definitions(ga_build_config INTERFACE GA_ENABLE_AGENT_RUNTIME=1)
else()
    target_compile_definitions(ga_build_config INTERFACE GA_ENABLE_AGENT_RUNTIME=0)
endif()
if(MSVC)
    target_compile_options(ga_build_config INTERFACE /source-charset:utf-8)
endif()
if(WIN32)
    target_include_directories(ga_build_config INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows)
    target_compile_definitions(ga_build_config INTERFACE WIN32_LEAN_AND_MEAN NOMINMAX GA_PLATFORM_WINDOWS=1)
endif()
if(USE_DX11)
    target_compile_definitions(ga_build_config INTERFACE USE_DX11=1)
    target_include_directories(ga_build_config INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/dxTools)
endif()
if(USE_VULKAN)
    if(NOT DEFINED ENV{VULKAN_SDK})
        message(FATAL_ERROR "not defined environment variable:VULKAN_SDK")
    else()
        message("found vulkan sdk path " $ENV{VULKAN_SDK})
    endif()
    file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" ga_vulkan_sdk)
    target_compile_definitions(ga_build_config INTERFACE USE_VULKAN=1 VK_USE_PLATFORM_WIN32_KHR VULKAN_HPP_NO_EXCEPTIONS)
    target_include_directories(ga_build_config INTERFACE "${ga_vulkan_sdk}/Include")
endif()

# Third-party bundled libraries
set(GA_THIRDPARTY_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/adler32.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/compress.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/crc32.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/deflate.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/gzclose.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/gzlib.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/gzread.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/gzwrite.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/infback.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/inffast.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/inflate.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/inftrees.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/ioapi.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/iowin32.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/mztools.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/trees.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/uncompr.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/unzip.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/zip.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/zip/zutil.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/stb/stb_image.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/pcg/pcg_basic.c
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/imgui/imgui.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/imgui/imgui_draw.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/imgui/imgui_widgets.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/ImGuizmo/ImGuizmo.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/OpenGL/glad.c
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/OpenGL/glad_wgl.c
)
if(WIN32)
    list(APPEND GA_THIRDPARTY_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/imgui/win/imgui_impl_win32.cpp)
endif()
if(USE_DX11)
    list(APPEND GA_THIRDPARTY_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/dxTools/BinaryReader.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/dxTools/DDSTextureLoader.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/imgui/dx11/imgui_impl_dx11.cpp
    )
endif()
if(USE_VULKAN)
    list(APPEND GA_THIRDPARTY_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/imgui/vulkan/imgui_impl_vulkan.cpp)
endif()
source_group_by_dir(GA_THIRDPARTY_SOURCES)
add_library(ga_thirdparty STATIC ${GA_THIRDPARTY_SOURCES})
target_link_libraries(ga_thirdparty PUBLIC ga_build_config)
if(MSVC)
    target_compile_options(ga_thirdparty PRIVATE /W0)
endif()

add_library(ufbx STATIC ThirdParty/ufbx/ufbx.c)
target_include_directories(ufbx PUBLIC ThirdParty/ufbx)
if(MSVC)
    target_compile_options(ufbx PRIVATE /W0)
endif()

# Lightweight runtime & offline block compressor (BC1/BC4/BC5/BC7 with compact tables)
set(GA_BC7ENC_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/bc7enc_rdo/bc7enc.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/bc7enc_rdo/rgbcx.cpp
)
add_library(ga_bc7enc STATIC ${GA_BC7ENC_SOURCES})
target_include_directories(ga_bc7enc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/bc7enc_rdo)
target_compile_features(ga_bc7enc PUBLIC cxx_std_17)
target_compile_definitions(ga_bc7enc PRIVATE RGBCX_USE_SMALLER_TABLES=1)
if(MSVC)
    target_compile_options(ga_bc7enc PRIVATE /W0)
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/JoltPhysics.cmake")

# Cross-platform core common library (shared with AndroidEngine.cmake)
source_group_by_dir(GA_CORE_COMMON_SOURCES)
add_library(ga_core_common STATIC ${GA_CORE_COMMON_SOURCES})
target_link_libraries(ga_core_common PRIVATE ga_mesh_simplifier PUBLIC ga_build_config ga_thirdparty ufbx ga_bc7enc ga_jolt)

# OpenGL backend
set(GA_OPENGL_SOURCES
    ${GA_GL_COMMON_SOURCES}
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/OpenGL/OpenGLContextWGL.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/OpenGL/OpenGLRenderDevice.cpp
)
source_group_by_dir(GA_OPENGL_SOURCES)
add_library(ga_opengl STATIC ${GA_OPENGL_SOURCES})
target_link_libraries(ga_opengl PUBLIC ga_build_config)

# DX11 backend
if(USE_DX11)
    set(GA_DX11_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/engine/DX11/BufferDX11.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/engine/DX11/FormatDX11.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/engine/DX11/GuiDX11.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/engine/DX11/RendererDX11.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/engine/DX11/RenderStateDx11.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/engine/DX11/ShaderAssetsDX11.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/engine/DX11/ShaderDX11.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/engine/DX11/TextureDX11.cpp
    )
    source_group_by_dir(GA_DX11_SOURCES)
    add_library(ga_dx11 STATIC ${GA_DX11_SOURCES})
    target_link_libraries(ga_dx11 PUBLIC ga_build_config)
endif()

# Vulkan backend
if(USE_VULKAN)
    set(ga_spirv_reflect "${ga_vulkan_sdk}/Source/SPIRV-Reflect")
    if(NOT EXISTS "${ga_spirv_reflect}/spirv_reflect.c")
        message(FATAL_ERROR "Vulkan SDK SPIRV-Reflect sources are required under Source/SPIRV-Reflect.")
    endif()
    set(GA_VULKAN_SOURCES
        ${GA_VULKAN_COMMON_SOURCES}
        ${CMAKE_CURRENT_SOURCE_DIR}/engine/vulkan/VulkanRayTracing.cpp
    )
    source_group_by_dir(GA_VULKAN_SOURCES)
    add_library(ga_vulkan STATIC ${GA_VULKAN_SOURCES} "${ga_spirv_reflect}/spirv_reflect.c")
    target_include_directories(ga_vulkan PRIVATE "${ga_spirv_reflect}")
    target_link_libraries(ga_vulkan PUBLIC ga_build_config "${ga_vulkan_sdk}/Lib/vulkan-1.lib")
endif()

# Umbrella runtime engine static library (preserves downstream link contract)
set(GA_ENGINE_RUNTIME_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Core/Console.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Core/engine.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/System/dirent.c
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/System/Platform.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/System/umconverter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/System/vmquery.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Resource/FileSystem.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Resource/MaterialRuntime.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Resource/MaterialSystem.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Resource/PakFile.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Resource/ResourceManager.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Resource/AssetValidation.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Shader/ShaderEffect.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/Shader/framework/lexer.cpp
)
if(WIN32)
    list(APPEND GA_ENGINE_RUNTIME_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/DeviceWindowWin.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/FrameReadbackWin.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/LogBackendWin.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/entry.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/GuiWin.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/Input.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/NamedPipe.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/RenderDocWin.cpp
    )
endif()
source_group_by_dir(GA_ENGINE_RUNTIME_SOURCES)

add_library(engine STATIC ${GA_ENGINE_RUNTIME_SOURCES})
target_link_libraries(engine PUBLIC ga_core_common ga_thirdparty ga_opengl)
include(cmake/Audio.cmake)
if(USE_DX11)
    target_link_libraries(engine PUBLIC ga_dx11)
endif()
if(USE_VULKAN)
    target_link_libraries(engine PUBLIC ga_vulkan)
endif()
if(WIN32)
    target_link_libraries(engine PRIVATE advapi32 psapi shell32 PUBLIC ole32 windowscodecs)
endif()


if(WIN32 AND (USE_DX11 OR USE_VULKAN))
    add_library(ga_fbxviewer_core STATIC
        ${GA_FBXVIEWER_CORE_SOURCES}
    )
    target_include_directories(ga_fbxviewer_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/sample/FBXViewer)
    target_compile_options(ga_fbxviewer_core PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_link_libraries(ga_fbxviewer_core PUBLIC engine ufbx)

    add_executable(FBXViewer WIN32
        sample/FBXViewer/FBXViewer.cpp
        sample/FBXViewer/FbxPreview.cpp
        sample/FBXViewer/FbxPreviewPlatformWin.cpp
    )
    target_compile_features(FBXViewer PRIVATE cxx_std_17)
    target_compile_options(FBXViewer PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_link_options(FBXViewer PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:wmainCRTStartup>)
    # Viewer samples share shader assets. Building a pack does not compile the FBXViewer executable.
    set(viewerArtifactDir "${CMAKE_CURRENT_BINARY_DIR}")
    if(CMAKE_CONFIGURATION_TYPES)
        string(APPEND viewerArtifactDir "/$<CONFIG>")
    endif()
    set(fbxShaderRoot "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/shader/dx11")
    target_compile_definitions(FBXViewer PRIVATE "GA_FBX_SHADER_ROOT=L\"${fbxShaderRoot}\"")
    target_link_libraries(FBXViewer PRIVATE ga_fbxviewer_core winmm ole32 shell32 windowscodecs)
    if(USE_VULKAN)
        include(cmake/FbxViewerVulkanShaders.cmake)
        ga_add_viewer_vulkan_shaders("${fbxShaderRoot}")
    endif()

    add_custom_target(ViewerShaderPacks)
    add_custom_target(FBXViewerPublish DEPENDS FBXViewer ViewerShaderPacks)

    add_executable(FBXViewerSwitchTest sample/FBXViewer/FbxPreviewSwitchTest.cpp)
    target_compile_options(FBXViewerSwitchTest PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_link_libraries(FBXViewerSwitchTest PRIVATE ga_fbxviewer_core winmm)

    if(USE_DX11)
        add_executable(ShaderPackDX11 tools/ShaderPackDX11.cpp)
        target_compile_options(ShaderPackDX11 PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
        target_link_libraries(ShaderPackDX11 PRIVATE engine dxguid)

        add_custom_target(FBXViewerPublishDX11
            COMMAND ShaderPackDX11 "${fbxShaderRoot}" "${viewerArtifactDir}/fbxviewer.shaderpack"
            DEPENDS ShaderPackDX11
            COMMENT "Publishing FBXViewer DX11 shaders"
            VERBATIM)
        add_dependencies(ViewerShaderPacks FBXViewerPublishDX11)
    endif()
    if(USE_VULKAN)
        add_executable(ShaderPackVulkan tools/ShaderPackVulkan.cpp)
        target_compile_options(ShaderPackVulkan PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
        target_link_libraries(ShaderPackVulkan PRIVATE engine)

        add_custom_target(FBXViewerPublishVulkan
            COMMAND ShaderPackVulkan "${viewerArtifactDir}/fbxviewer.vulkan" "${viewerArtifactDir}/fbxviewer.vulkan.shaderpack"
            DEPENDS FBXViewerVulkanShaders ShaderPackVulkan
            COMMENT "Publishing FBXViewer Vulkan shaders"
            VERBATIM)
        add_dependencies(ViewerShaderPacks FBXViewerPublishVulkan)
    endif()
endif()

include(cmake/TextureGen.cmake)
if(TARGET FBXViewerPublish AND TARGET TextureGenPublish)
    add_custom_target(FBXViewerTextureGenAssets DEPENDS TextureGenPublish)
    if(USE_DX11)
        add_custom_command(TARGET FBXViewerTextureGenAssets POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${texture_dir}/texturegen.shaderpack" "${viewerArtifactDir}"
            VERBATIM)
    endif()
    if(USE_VULKAN)
        add_custom_command(TARGET FBXViewerTextureGenAssets POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${texture_dir}/texturegen.vulkan.shaderpack" "${viewerArtifactDir}"
            VERBATIM)
    endif()
    add_dependencies(FBXViewer FBXViewerTextureGenAssets)
    add_dependencies(FBXViewerPublish FBXViewerTextureGenAssets)
endif()
include(cmake/CharacterSample.cmake)
if(WIN32 AND TARGET ViewerShaderPacks)
    foreach(test IN ITEMS ParticleGpuTests SceneRendererGpuTests)
        add_executable(${test} WIN32 ${CMAKE_CURRENT_SOURCE_DIR}/../tests/${test}.cpp)
        target_compile_options(${test} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
        target_link_options(${test} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:wmainCRTStartup>)
        target_link_libraries(${test} PRIVATE engine winmm)
        add_dependencies(${test} ViewerShaderPacks)
        if(BUILD_TESTING)
            foreach(backend IN ITEMS dx11 vulkan)
                if((backend STREQUAL "dx11" AND USE_DX11) OR (backend STREQUAL "vulkan" AND USE_VULKAN))
                    add_test(NAME ${test}_${backend} COMMAND ${test} ${backend})
                    set_tests_properties(${test}_${backend} PROPERTIES LABELS "gpu" RUN_SERIAL TRUE TIMEOUT 60)
                endif()
            endforeach()
        endif()
    endforeach()
endif()
include(cmake/ScenePlayer.cmake)
include(cmake/DigitalHuman.cmake)
include(cmake/HairSample.cmake)
include(cmake/AssetIngest.cmake)

add_executable(GaUnitTests
    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/TerrainHydrologyTests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/TerrainFeatureTests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/CameraProjectionTests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/SceneFrameTests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/ParticleEffectTests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/PhysicsTests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/MeshGenTests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/GaUnitTests.cpp)
target_compile_options(GaUnitTests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
target_compile_definitions(GaUnitTests PRIVATE
    "GA_TEST_ASSETS_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/../tests/assets\""
    "GA_CHARACTER_ASSETS_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/sample/character\"")
target_link_libraries(GaUnitTests PRIVATE engine)
foreach(test IN ITEMS CsmTests ClusteredLightingTests AtmosphereTests)
    add_executable(${test} ${CMAKE_CURRENT_SOURCE_DIR}/../tests/${test}.cpp)
    target_link_libraries(${test} PRIVATE engine)
    add_test(NAME ${test} COMMAND ${test})
    set_tests_properties(${test} PROPERTIES LABELS "cpu")
endforeach()
if(TARGET ga_fbxviewer_core)
    add_executable(FBXViewerCoreTests ${CMAKE_CURRENT_SOURCE_DIR}/../tests/FBXViewerCoreTests.cpp)
    target_compile_options(FBXViewerCoreTests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_compile_definitions(FBXViewerCoreTests PRIVATE "GA_TEST_ASSETS_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/../tests/assets\"")
    target_link_libraries(FBXViewerCoreTests PRIVATE ga_fbxviewer_core engine)
    add_test(NAME FBXViewerCoreTests COMMAND FBXViewerCoreTests)
    set_tests_properties(FBXViewerCoreTests PROPERTIES LABELS "cpu")
endif()

add_executable(OceanTests ${CMAKE_CURRENT_SOURCE_DIR}/../tests/OceanTests.cpp)
target_link_libraries(OceanTests PRIVATE engine)
add_test(NAME OceanTests COMMAND OceanTests)
set_tests_properties(OceanTests PROPERTIES LABELS "cpu")

add_executable(P4Tests ${CMAKE_CURRENT_SOURCE_DIR}/../tests/P4Tests.cpp)
target_link_libraries(P4Tests PRIVATE engine)
target_compile_definitions(P4Tests PRIVATE "GA_P4_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}/..\"")
add_test(NAME P4Tests COMMAND P4Tests)
set_tests_properties(P4Tests PROPERTIES LABELS "cpu")

# CTest registrations
add_test(NAME GaUnitTests COMMAND GaUnitTests)
set_tests_properties(GaUnitTests PROPERTIES LABELS "cpu")

if(TARGET FBXViewerSwitchTest)
    add_test(NAME FBXViewerSwitchTest
        COMMAND FBXViewerSwitchTest --viewport
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set_tests_properties(FBXViewerSwitchTest PROPERTIES LABELS "gpu")
    if(USE_DX11)
        add_test(NAME FBXViewerBloom
            COMMAND FBXViewerSwitchTest --bloom "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/shader/dx11"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(FBXViewerBloom PROPERTIES LABELS "gpu")
        add_test(NAME Dx11RhiTextureArray
            COMMAND FBXViewerSwitchTest --dx11-texarray "${CMAKE_CURRENT_SOURCE_DIR}/../tests/assets/rhi-texarray"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(Dx11RhiTextureArray PROPERTIES LABELS "gpu")
        add_test(NAME Dx11RhiIndirect
            COMMAND FBXViewerSwitchTest --dx11-indirect "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/shader/dx11"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(Dx11RhiIndirect PROPERTIES LABELS "gpu")
        add_test(NAME Dx11RhiTerrain
            COMMAND FBXViewerSwitchTest --dx11-terrain "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/shader/dx11"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(Dx11RhiTerrain PROPERTIES LABELS "gpu")
    endif()
    if(TARGET FBXViewerVulkanShaders)
        set(vulkanRhiTestShaders "${CMAKE_CURRENT_BINARY_DIR}/vulkan-rhi-test")
        ga_add_vulkan_rhi_test_shader("${vulkanRhiTestShaders}")
        add_dependencies(FBXViewerSwitchTest FBXViewerVulkanShaders VulkanRhiTestShaders)
        add_test(NAME FBXViewerVulkanUnlit
            COMMAND FBXViewerSwitchTest --vulkan-unlit "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.vulkan"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiRenderTargets
            COMMAND FBXViewerSwitchTest --vulkan-targets "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.vulkan"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiCompute
            COMMAND FBXViewerSwitchTest --vulkan-compute "${vulkanRhiTestShaders}"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiTextureArray
            COMMAND FBXViewerSwitchTest --vulkan-texarray "${vulkanRhiTestShaders}"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiIndirect
            COMMAND FBXViewerSwitchTest --vulkan-indirect "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.vulkan"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiTerrain
            COMMAND FBXViewerSwitchTest --vulkan-terrain "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.vulkan"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiHdrAndFxaa
            COMMAND FBXViewerSwitchTest --vulkan-hdr "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.vulkan"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiShadows
            COMMAND FBXViewerSwitchTest --vulkan-shadows "${CMAKE_CURRENT_SOURCE_DIR}/../tests/assets/fbx/cube.fbx"
                "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.vulkan"
                "${CMAKE_CURRENT_SOURCE_DIR}/../tests/assets/fbx/vertex-attributes.fbx"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiSkinning
            COMMAND FBXViewerSwitchTest --vulkan-skinning "${CMAKE_CURRENT_SOURCE_DIR}/../tests/assets/fbx/animation/model.fbx"
                "${CMAKE_CURRENT_SOURCE_DIR}/../tests/assets/fbx/cube.fbx"
                "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.vulkan"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiRayTracing
            COMMAND FBXViewerSwitchTest --vulkan-raytracing "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.vulkan"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        add_test(NAME VulkanRhiShaderPack
            COMMAND FBXViewerSwitchTest --vulkan-pack "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.vulkan"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(VulkanRhiShaderPack PROPERTIES LABELS "cpu")
        set_tests_properties(FBXViewerVulkanUnlit VulkanRhiRenderTargets VulkanRhiCompute VulkanRhiTextureArray
            VulkanRhiIndirect VulkanRhiTerrain VulkanRhiHdrAndFxaa VulkanRhiShadows VulkanRhiSkinning VulkanRhiRayTracing
            PROPERTIES LABELS "gpu" RESOURCE_LOCK "vulkan_rhi_test_log")
    endif()
endif()

# CMake VS generator sets LinkLibraryDependencies=false; MSBuild may skip relinking EXEs
# when only engine.lib changes. Import overrides (see cmake/MSBuildLinkLibraryDependencies.props).
if(MSVC)
    set(_ga_msvc_link_deps_props "${CMAKE_CURRENT_SOURCE_DIR}/cmake/MSBuildLinkLibraryDependencies.props")
    if(EXISTS "${_ga_msvc_link_deps_props}")
        set_property(TARGET GaUnitTests
            PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        if(TARGET FBXViewer)
            set_property(TARGET FBXViewer PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
        if(TARGET TextureGenTest)
            set_property(TARGET TextureGenTest PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
        if(TARGET FBXViewerSwitchTest)
            set_property(TARGET FBXViewerSwitchTest PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
        if(TARGET ShaderPackDX11)
            set_property(TARGET ShaderPackDX11 PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
        if(TARGET ShaderPackVulkan)
            set_property(TARGET ShaderPackVulkan PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
        if(TARGET CharacterSample)
            set_property(TARGET CharacterSample PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
        if(TARGET DigitalHumanSample)
            set_property(TARGET DigitalHumanSample PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
        if(TARGET HairSample)
            set_property(TARGET HairSample PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
        if(TARGET AssetIngest)
            set_property(TARGET AssetIngest PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
        if(TARGET AssetIngestTests)
            set_property(TARGET AssetIngestTests PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
        endif()
    endif()
endif()
